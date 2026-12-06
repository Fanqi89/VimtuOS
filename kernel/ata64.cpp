// ata64.cpp - Vimtu64 精简 ATA PIO 驱动（安装程序专用）
//
// 端口序列与 boot/loader64.asm 的保护模式读盘一致（那套已在两个模拟器上验过）：
//   * 只做 PIO；等 DRQ / 等写完成默认由 **IRQ14 中断唤醒**（hlt 循环 + 完成标志），
//     IRQ 不可用/超时（从通道、IF=0、平台不投递）自动回退到轮询交替状态寄存器 0x3F6
//     （注意：读主状态 0x1F7 会清掉 pending 中断，中断路径里正好用它清设备中断请求）
//   * 每个扇区等一次 DRQ，再搬 256 个字；读/写命令收尾都等一次"完成中断"
//   * 写盘用 0x30 (WRITE SECTORS) + 每个扇区等 DRQ 后写 256 个字，最后等 BSY/DRQ 清零
// ★ 驱动器号分派（见 ata64.h 的统一驱动器号）：8..15 = AHCI(SATA) 盘（ahci64.*）、
//   16.. = NVMe 命名空间（nvme64.*）—— 上层（setup64/part64/vfs64/store64）一行都不用改。
#include "ata64.h"
#include "ahci64.h"     // ★ item 5a：驱动器号 8..15 时把识别/读写分派到 AHCI(SATA)
#include "nvme64.h"     // ★ item 6：驱动器号 16.. 时把识别/读写分派到 NVMe
#include "port.h"
#include "debug64.h"
#include "x86_64.h"      // pic_unmask64 / g_ticks64：IRQ14 等待与超时计时
#include "hwinfo64.h"    // ★ 批次 B：IDENTIFY 成功后把型号/容量填进 hwinfo64 的磁盘表
#include "pci64.h"      // ★ v0.14.2 项3：BMDMA 可行性实测要读 PCI 00:01.1 的配置空间

// ★ 批次 O：USB 存储（U 盘）—— 驱动器号 ≥ ATA64_USB_BASE 时把识别/读分派到 USB 模块。
//   只在**系统内核**里链接：安装介质内核（-DVIMTU_INSTALLER_MEDIA=1）不链 usb64.cpp ——
//   U 盘因此绝不会出现在安装向导的磁盘表里、也就绝不会被当成安装目标（见 kernel/setup64.cpp）。
//   宏隔离而不是加"空实现"：安装内核里 usb64_msc_* 的调用点整段消失，链接期不会有未定义符号。
#if !defined(VIMTU_INSTALLER_MEDIA)
#include "usb64.h"
#include "xhci64.h"     // ★ xHCI 的 U 盘也走同一段驱动器号（24..）：顺序 = 先 UHCI 后 xHCI
#define ATA64_HAVE_USB64 1
#endif

// ---------------- 端口基址 ----------------
static inline uint16_t base_port(int drive) {
    return (drive & 2) ? 0x170 : 0x1F0;          // 2,3 = secondary
}
static inline uint16_t ctrl_port(int drive) {
    return (drive & 2) ? 0x376 : 0x3F6;          // 交替状态寄存器
}

// ==================== IRQ14（中断驱动等待 + 超时回退轮询）====================
// 机制：
//   1) 命令发出前 ata64_irq_arm()：关中断清"完成标志"，保证不会把上一条命令的 IRQ
//      当成这一条的完成信号；
//   2) IRQ14 到达：irq14_handler() 置完成标志 + 读主状态寄存器（清设备中断请求）留快照；
//   3) 等待方 ata_wait_drq_irq()：hlt 循环检查标志，等到后读状态判定 DRQ/ERR；
//      超时（IRQ 被屏蔽/设备不投递/从通道/IF=0）自动回退原 PIO 轮询，把这次等待计入
//      polled，并只打印一次告警 —— 绝不挂死、绝不误判成功。
#define ATA64_IRQ_TIMEOUT_TICKS 40                  // 40 * 4ms = 160ms（PIT 250Hz）
#define ATA64_IRQ_STATUS_PORT   0x1F7               // 主通道主状态寄存器（读它清设备中断请求）

volatile uint32_t ata64_irq14_irqs   = 0;           // IRQ14 到达次数
volatile uint32_t ata64_irq14_reads  = 0;           // 由中断唤醒完成的等待次数
volatile uint32_t ata64_irq14_polled = 0;           // 超时回退到轮询的等待次数

static volatile uint8_t g_ata64_irq_pending  = 0;   // 1 = 有一条主通道命令的完成中断
static volatile uint8_t g_ata64_irq_status   = 0;   // 中断时读到的状态寄存器快照（诊断用）
static volatile uint8_t g_ata64_irq_enabled  = 0;   // ata64_init64() 成功后为 1
static volatile uint8_t g_ata64_irq_timeout_logged = 0;

static inline bool ata64_irqs_on() {
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0" : "=r"(fl));
    return (fl & 0x200ULL) != 0;                    // RFLAGS.IF
}

// 命令发出前调用：清完成标志。关中断做，避免"清"与"中断置位"互相覆盖。
static inline void ata64_irq_arm(int drive) {
    if (!g_ata64_irq_enabled || (drive & 2)) return;
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(fl) : : "memory");
    g_ata64_irq_pending = 0;
    if (fl & 0x200ULL) __asm__ volatile("sti" ::: "memory");
}

extern "C" void irq14_handler() {
    g_ata64_irq_status  = inb(ATA64_IRQ_STATUS_PORT);   // 读主状态：清设备中断请求 + 留快照
    g_ata64_irq_pending = 1;
    ata64_irq14_irqs++;
}

static inline uint8_t drive_select(int drive) {
    // 0xE0 = bit7(1) + bit6(LBA=1) + bit5(1) + bit4(DRV: 0=主盘/1=从盘)
    // ★ 踩坑记录：这里原来写的是 0xA0（bit6=0 → CHS 模式）。IDENTIFY 不看这一位，
    //   所以"识别正常"，但随后的 READ/WRITE 会被设备以 ABRT（err=0x04）中止。
    //   必须用 0xE0 才是 LBA 模式。
    return (uint8_t)(0xE0 | ((drive & 1) ? 0x10 : 0x00));
}

// 约 400ns 延时：连读 4 次交替状态
static void ata_delay(int drive) {
    for (int i = 0; i < 4; i++) (void)inb(ctrl_port(drive));
}

// 等 BSY=0：返回 false 表示超时（无设备）
static bool ata_wait_ready(int drive) {
    const uint16_t io = base_port(drive);
    for (uint32_t spin = 0; spin < 1000000; spin++) {
        const uint8_t st = inb((uint16_t)(io + 7));
        if (st == 0) return false;                    // 无设备：状态总线浮空
        if (!(st & 0x80)) return true;                 // BSY=0
    }
    return false;
}

// 等 DRQ（数据就绪）

// ==================== ★ v0.12.14：PIO 数据搬运用 rep insw/outsw ====================
// 现场（用户报“IDE 模式下装载要 18 秒”）：[ELF64] perf 里 copy_cyc 占 total 的 99.5%，
//   而每个扇区是 `for (i<256) *p++ = inw(io);` —— **256 次独立的端口读**。
//   QEMU TCG 下每次端口访存都要出一次 JIT 调度（2.7 MB = 5,419 扇区 × 256 = 1.39M 次），
//   真机上也是一次一次的 I/O 延迟。标准做法是 **rep insw / rep outsw**：
//   一条指令搬完整个扇区（）。语义一模一样（都是 16-bit 读 PIO 数据口），
//   只是把 256 次调度变成 1 次。字节序不变（x86 小端，与原来 `*p++ = inw()` 逐字相同）。
//   注意：**不能**把多个扇区合并一次 rep：PIO 每一个扇区都要一次 DRQ 握手，设备缓存只有 1 扇区。
static inline void ata_pio_read64(uint16_t io, void* buf, uint32_t words) {
    uint16_t* p = (uint16_t*)buf;
    __asm__ volatile("cld; rep insw"
                     : "+D"(p), "+c"(words)
                     : "d"(io)
                     : "memory");
}
static inline void ata_pio_write64(uint16_t io, const void* buf, uint32_t words) {
    const uint16_t* p = (const uint16_t*)buf;
    __asm__ volatile("cld; rep outsw"
                     : "+S"(p), "+c"(words)
                     : "d"(io)
                     : "memory");
}
static bool ata_wait_drq(int drive) {
    const uint16_t io = base_port(drive);
    ata64_dbg_polls = 0;
    for (uint32_t spin = 0; spin < 2000000; spin++) {
        const uint8_t st = inb((uint16_t)(io + 7));
        ata64_dbg_polls++;
        if (st & 0x01) { ata64_dbg_reason = 2; return false; }   // ERR
        if (st & 0x08) return true;                              // DRQ
    }
    ata64_dbg_reason = 3;                                        // DRQ 超时
    return false;
}

// 前置声明（定义在下面的"等 DRQ（IRQ 优先）"一节；本函数超时要回退到它）
static bool ata_wait_drq_irq(int drive);
// ★ v0.7.9：同一条 PIO 命令**内部跨扇区**的 DRQ 等待——**有界自旋**。
//   为什么（实测）：之前每个扇区都走 ata_wait_drq_irq()，那会 hlt 到下一个 PIT 到来（>=4ms）。
//   32 扇区的 inode 表窗口读取实测 ~80ms，而一次路径解析要 48 次窗口重填
//   → 每个图标从卷装载 ~3.6s → 开始菜单一帧 >20s → 看门狗蓝屏。
//   安全性：命令的**第一个**扇区仍走原路径（IRQ 优先 + 160ms 兜底 + 轮询回退）；
//   这里只自旋很小的上限（约 2ms 的 inb 次数），超时就回退到原等待——
//   所以最坏情况与改动前完全一样，绝不挂死、绝不误判成功。
static bool ata_wait_drq_fast(int drive) {
    const uint16_t io = base_port(drive);
    for (uint32_t spin = 0; spin < 20000; spin++) {
        const uint8_t st = inb((uint16_t)(io + 7));
        if (st & 0x01) { ata64_dbg_reason = 2; return false; }   // ERR
        if (st & 0x08) return true;                              // DRQ 已就绪
    }
    return ata_wait_drq_irq(drive);              // 慢设备：回退到原路径（含轮询回退）
}

// 状态快查：1=DRQ 就绪、-1=ERR、0=还没好。读主状态寄存器会清设备中断请求。
static inline int ata64_check_drq64(int drive) {
    const uint8_t st = inb((uint16_t)(base_port(drive) + 7));
    ata64_dbg_polls = 0;
    if (st & 0x01) { ata64_dbg_reason = 2; return -1; }
    if (st & 0x08) return 1;
    return 0;
}

// 等 DRQ：优先由 IRQ14 唤醒；不适用（从通道/中断关闭/IF=0）或超时就回退到上面的轮询。
// polled 计数 + 只告警一次；回退后就是旧驱动逻辑，绝不挂死、绝不误判成功。
//
// ★ 快速路径：先看一眼状态。原因：上一条命令的完成中断可能与本条命令的中断"折叠"成
//   一次（完成标志只有一个），只看标志会白等一个 160ms 超时窗口。状态里已经有 DRQ/ERR
//   就直接收工 —— 这不是轮询循环，只是一次非阻塞检查。
static bool ata_wait_drq_irq(int drive) {
    if (!g_ata64_irq_enabled || (drive & 2) || !ata64_irqs_on()) {
        return ata_wait_drq(drive);                    // 老实的轮询：行为与改动前一致
    }
    {
        const int quick = ata64_check_drq64(drive);
        if (quick) {
            g_ata64_irq_pending = 0;
            if (quick > 0) { ata64_irq14_reads++; return true; }
            return false;
        }
    }
    const uint64_t t0 = g_ticks64;
    for (;;) {
        if (g_ata64_irq_pending) {
            g_ata64_irq_pending = 0;
            const int r = ata64_check_drq64(drive);    // 读主状态：清设备中断请求
            if (r) { if (r > 0) { ata64_irq14_reads++; return true; } return false; }
            // 既非 DRQ 也非 ERR（BSY 未落/伪中断）：继续等，超时后回退
        }
        if (g_ticks64 - t0 > ATA64_IRQ_TIMEOUT_TICKS) {
            ata64_irq14_polled++;
            if (!g_ata64_irq_timeout_logged) {
                g_ata64_irq_timeout_logged = 1;        // 只打印一次，避免刷屏
                dbg64_str("[ATA64] irq14 timeout -> fallback to polling");
                dbg64_nl();
            }
            return ata_wait_drq(drive);                // 回退：原 PIO 轮询
        }
        __asm__ volatile("hlt");                       // 让出 CPU，等 IRQ14/PIT 唤醒
    }
}

// 等命令完成（BSY=0 且 DRQ=0）：读/写两条路径的收尾都走它。同样带状态快查快速路径。
static bool ata_wait_done_irq(int drive) {
    const uint16_t io = base_port(drive);
    if (g_ata64_irq_enabled && !(drive & 2) && ata64_irqs_on()) {
        {
            const uint8_t st = inb((uint16_t)(io + 7));
            if (st & 0x01) return false;
            if (!(st & 0x80) && !(st & 0x08)) {
                g_ata64_irq_pending = 0; ata64_irq14_reads++; return true;
            }
        }
        const uint64_t t0 = g_ticks64;
        for (;;) {
            if (g_ata64_irq_pending) {
                g_ata64_irq_pending = 0;
                const uint8_t st = inb((uint16_t)(io + 7));
                if (st & 0x01) return false;
                if (!(st & 0x80) && !(st & 0x08)) { ata64_irq14_reads++; return true; }
            }
            if (g_ticks64 - t0 > ATA64_IRQ_TIMEOUT_TICKS) {
                ata64_irq14_polled++;
                if (!g_ata64_irq_timeout_logged) {
                    g_ata64_irq_timeout_logged = 1;
                    dbg64_str("[ATA64] irq14 timeout -> fallback to polling");
                    dbg64_nl();
                }
                break;                                 // 回退：原 PIO 轮询
            }
            __asm__ volatile("hlt");
        }
    }
    for (uint32_t spin = 0; spin < 2000000; spin++) {  // 原轮询逻辑（回退路径）
        const uint8_t st = inb((uint16_t)(io + 7));
        if (st & 0x01) return false;
        if (!(st & 0x80) && !(st & 0x08)) return true;
    }
    return false;
}

// ---------------- 枚举接口（统一驱动器号，见 ata64.h）----------------
// 上层（setup64 / part64 / drive64）用它枚举，不要自己写 for (d=0; d<4; d++)：
//   槽 0..3 -> 驱动器号 0..3（PATA）；其后 -> 8,9,...（AHCI 盘）；再后 -> 16,17,...（NVMe 命名空间）；
//   最后 -> 24..（★ 批次 O：USB 存储）。
// ★ 顺序有讲究：先 PATA、再 AHCI、NVMe、最后 USB —— 与"驱动器号从小往大"一致，界面行序稳定。
// USB 存储的"可用块设备"数量（**安装介质内核里恒为 0**：那份内核不链 usb64.cpp，
// 见文件头/ata64.h 的说明 —— U 盘绝不会成为安装目标）。
// ★ 统一分派（xHCI 批次 + ★ 本轮 EHCI）：驱动器号 24.. 的**顺序固定 = 先 UHCI（usb64）后 xHCI（xhci64）**；
//   ★ 本轮起 usb64_msc_* 已经是"UHCI + EHCI"的**门面**（见 kernel/usb64.h），所以这里的
//   `u = usb64_msc_count64()` 自然把两段都算进来，偏移量 u 也就是 xHCI 段的起点 —— 本文件**不用改**。
//   为什么集中在这三个小函数里：驱动器号 -> 具体模块的映射只有一处，下面 ata64_identify /
//   ata64_read 两个调用点都走它（write 只打"只读"点，不涉及模块），界面行序稳定。
#ifdef ATA64_HAVE_USB64
static bool ata64_usb_info(int k, char* model, int model_cap, uint64_t* sectors_512) {
    const int u = usb64_msc_count64();
    if (k < u) return usb64_msc_info64(k, model, model_cap, sectors_512);
    return xhci64_msc_info64(k - u, model, model_cap, sectors_512);
}
static bool ata64_usb_read(int k, uint32_t lba, uint32_t count, void* buf) {
    const int u = usb64_msc_count64();
    if (k < u) return usb64_msc_read64(k, lba, count, buf);
    return xhci64_msc_read64(k - u, lba, count, buf);
}
#endif
static int ata64_usb_count() {
#ifdef ATA64_HAVE_USB64
    return usb64_msc_count64() + xhci64_msc_count64();
#else
    return 0;
#endif
}
int ata64_drive_count64() { return 4 + ahci64_count64() + nvme64_count64() + ata64_usb_count(); }

int ata64_slot_to_drive64(int slot) {
    if (slot < 0) return -1;
    if (slot < 4) return slot;
    const int n = ahci64_count64();
    const int i = slot - 4;
    if (i < n) return ATA64_AHCI_BASE + i;      // AHCI 盘：驱动器号 8..
    const int m = nvme64_count64();
    const int j = i - n;
    if (j < m) return ATA64_NVME_BASE + j;      // NVMe 命名空间：驱动器号 16..
    const int u = ata64_usb_count();
    const int k = j - m;
    if (k < u) return ATA64_USB_BASE + k;       // ★ 批次 O：USB 存储（U 盘）：驱动器号 24..
    return -1;                                  // 越界（槽数比实际盘多时）
}

// ==================== ★ v0.10.1：设备容量闸门（越界 LBA 不许发给设备）====================
// 为什么要在**这一层**拦：越界 LBA 打给磁盘只会得到一条错误命令，而某些 HBA（实测 QEMU
//   ich9-ahci）在设备报错后**不清 PxCI**，整块盘会卡死到重启（ahci64 已有端口恢复兜底，
//   但更正确的做法是**根本别发出这条命令**）。
// 容量按盘缓存（第一次用到某盘时 IDENTIFY 一次，之后零成本）；盘不存在 / 容量未知时
//   不设限，保持既有行为（绝不因为闸门引入新的假失败）。
static uint64_t g_cap64[ATA64_MAX_DRIVE64];
static uint8_t  g_cap_known64[ATA64_MAX_DRIVE64];
static uint8_t  g_cap_warned64 = 0;

static bool ata64_range_ok64(int drive, uint32_t lba, uint32_t count, const char* what,
                             uint64_t caller) {
    if (drive < 0 || drive >= ATA64_MAX_DRIVE64) {
        if (g_cap_warned64 < 16) {
            g_cap_warned64++;
            dbg64_line_begin64();
            dbg64_str("[ATA64] range REFUSED (bad drive) op=");
            dbg64_str(what);
            dbg64_str(" drive=");
            dbg64_dec((uint64_t)(uint32_t)drive);
            dbg64_nl();
            dbg64_line_end64();
        }
        return false;
    }
    if (!g_cap_known64[drive]) {
        g_cap_known64[drive] = 1;
        DiskInfo di;
        if (ata64_identify(drive, &di) && di.present && !di.atapi) g_cap64[drive] = di.sectors;
        else g_cap64[drive] = 0;                       // 没盘/光驱：不设限，让下游按原样失败
    }
    const uint64_t cap = g_cap64[drive];
    if (cap == 0) return true;
    if ((uint64_t)lba + (uint64_t)count > cap) {
        if (g_cap_warned64 < 16) {
            g_cap_warned64++;
            dbg64_line_begin64();
            dbg64_str("[ATA64] range REFUSED (out of disk) op=");
            dbg64_str(what);
            dbg64_str(" drive=");
            dbg64_dec((uint64_t)(uint32_t)drive);
            dbg64_str(" lba=");
            dbg64_dec(lba);
            dbg64_str(" count=");
            dbg64_dec(count);
            dbg64_str(" cap=");
            dbg64_dec(cap);
            dbg64_str(" caller=0x");
            dbg64_hex64(caller);
            dbg64_nl();
            dbg64_line_end64();
        }
        return false;
    }
    return true;
}

// ---------------- IDENTIFY ----------------
// 分派：≥ ATA64_USB_BASE 走 USB 存储（★ 批次 O，型号来自 INQUIRY、容量来自 READ CAPACITY(10)）、
//       ≥ ATA64_NVME_BASE 走 NVMe、≥ ATA64_AHCI_BASE 走 AHCI（三者都复用同一份 DiskInfo）。
bool ata64_identify(int drive, DiskInfo* out) {
    out->present = false;
    out->atapi = false;
    out->sectors = 0;
    out->model[0] = 0;
#ifdef ATA64_HAVE_USB64
    if (drive >= ATA64_USB_BASE) {
        // ★ 批次 O：USB 存储（U 盘）。只读设备：atapi = false（它不是光驱），
        //   型号 = INQUIRY 的"厂商 + 型号"，sectors = 容量按 512B 换算的总扇区数。
        return ata64_usb_info(drive - ATA64_USB_BASE, out->model, 41, &out->sectors) &&
               (out->present = true);
    }
#endif
    if (drive >= ATA64_NVME_BASE) return nvme64_info64(drive - ATA64_NVME_BASE, out);
    if (drive >= ATA64_AHCI_BASE) return ahci64_info64(drive - ATA64_AHCI_BASE, out);
    if (drive < 0 || drive > 3) return false;   // 4..7 保留空洞：不映射任何设备
    const uint16_t io = base_port(drive);
    outb((uint16_t)(io + 6), drive_select(drive));
    ata_delay(drive);
    outb((uint16_t)(io + 2), 0);
    outb((uint16_t)(io + 3), 0);
    outb((uint16_t)(io + 4), 0);
    outb((uint16_t)(io + 5), 0);
    outb((uint16_t)(io + 7), 0xEC);                    // IDENTIFY DEVICE

    uint8_t st = inb((uint16_t)(io + 7));
    if (st == 0) return false;                         // 无设备
    if (!ata_wait_ready(drive)) return false;
    // ATAPI：IDENTIFY DEVICE 之后是 0x14 0xEB 签名（LBA mid/high 非零）
    const uint8_t mid = inb((uint16_t)(io + 4));
    const uint8_t hi  = inb((uint16_t)(io + 5));
    if (mid == 0x14 && hi == 0xEB) {
        // ★ 是 ATAPI：改走 IDENTIFY PACKET DEVICE(0xA1) 的正确路径。
        //   为什么不能"探测到签名就完事"：0xEC 对光驱是非法命令，设备会进入 ERR 状态，
        //   之后它可能**拒不接受 PACKET 命令**（实测：读载荷时卡在等 DRQ）。
        //   走 0xA1 既拿到型号，又把设备状态清干净。
        return ata64_atapi_identify(drive, out);
    }
    if (!ata_wait_drq(drive)) return false;

    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(io);

    out->present = true;
    out->atapi = false;
    // 型号：word 27..46，按大端字节序
    for (int i = 0; i < 20; i++) {
        out->model[i * 2]     = (char)(id[27 + i] >> 8);
        out->model[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    out->model[40] = 0;
    for (int i = 39; i >= 0 && out->model[i] == ' '; i--) out->model[i] = 0;   // 去尾空格
    out->sectors = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
    if (out->sectors == 0) {
        // 老盘用 word 57/58（CHS）；这里不换算，直接视为未知
        out->sectors = 0;
    }
    // ★ 批次 B：IDENTIFY 的**最终结果**填进 hwinfo64（任务管理器性能页/设置页的磁盘型号与容量
    //   就是从那里读的）。两点如实口径：
    //     * sectors==0（没给 LBA28 容量）时不填 —— 宁可不显示，也不写"0 容量"；
    //     * lba48 传 0：本驱动的读写路径只用 LBA28（见 ata64.h 的限制），不假装支持 LBA48。
    //   超时保护不在这里加：本函数每一步都走 ata_wait_ready/ata_wait_drq 的有界等待（带超时回退）。
    if (out->sectors > 0 && drive >= 0 && drive < (int)HW64_DISK_MAX) {
        hwinfo_set_disk64(drive, out->model, (uint64_t)out->sectors, 0);
    }
    return true;
}

// ==================== PATA PIO 分块（单条命令 ≤128 扇区）+ 每块重试 ====================
// ★ 为什么必须有这一层（批次 K 之后补的真缺陷，已在 128MB/64MB PATA 目标盘上复现）：
//   PATA 的扇区计数寄存器（io+2，0x1F2/0x172）只有 **8 位**：0..255，其中 0 表示 256。
//   fat64 写 48MB ESP 时 write_fats 一条命令要写 g_fatsz = 768 个扇区：768 & 0xFF = 0
//   -> 设备按"256 个扇区"执行，搬完就结束命令；主机却还在等第 257 个扇区的 DRQ ——
//   先撞 IRQ14 的 160ms 超时回退轮询，再轮询 200 万次后放弃。实测症状：
//   `[FAT64] FAIL fat-write` + `[ATA64] irq14 timeout -> fallback to polling`；
//   128MB 与 64MB PATA 目标盘**都**必失败，而 AHCI 目标盘全容量都正常（ahci64 内部
//   本来就按 128 扇区分块、CFIS 的计数字段是 16 位）→ 根因在**接口**，不在容量。
//   修法：把"一条 PATA 命令"封成 *_once（≤128 扇区），对外仍是 count 不限的接口：
//   自动分块 + 每块最多 ATA64_PIO_RETRY 次重试。128 扇区 = 64KB，与 ahci64 的分块、
//   part64 安装载荷的块大小一致（安装器在 PATA 盘上实测走通的正是这条 128 扇区路径）。
//   为什么这样不会再失败：每条命令的计数值都落在 8 位寄存器可表示的范围（1..128），
//   设备与主机的"还剩多少个扇区"始终一致；偶发失败也只重发当前这一块，语义不变。
static const uint32_t ATA64_PIO_MAX_SECTORS = 128;
static const int      ATA64_PIO_RETRY       = 3;

// ==================== ★ v0.14.2：PIO 时间分解（判据用，勿删）====================
// 为什么必须这个打点：上一轮只测到"157 次 16 KiB 读 ≈ 103 ms/次 ≈ 160 KB/s"，
//   但**不知道**这 103 ms 花在 (1) 等设备 DRQ 的延迟、(2) rep insw 的端口搬运、
//   还是 (3) 每条命令的固定开销。三者对应三种完全不同的改法
//   （加大批次 / 多扇区命令 / 上 DMA），猜错就是白改一轮。
//   这里按扇区把时间切成 drq 与 data 两段累计，每 2048 扇区（1 MiB）打一行。
//   ★ 只读计数与 rdtsc，不改任何判定逻辑；关掉它不会让读写行为有一丝变化。
static uint64_t g_ata_pio_cyc_drq, g_ata_pio_cyc_data;
static uint64_t g_ata_pio_sectors, g_ata_pio_cmds, g_ata_pio_polls;
static uint64_t g_ata_pio_next_mark = 2048;
static inline uint64_t ata_rdtsc64(void) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}
static uint8_t  ata64_multi_reason64 = 1;     // 自校验失败原因（1 too-small / 2 setmulti / 3 read-multi / 4 read-pio / 5 mismatch）
static bool ata_pio_read_once(int drive, uint32_t lba, uint32_t count, void* buf);   // 前向声明（自校验要用）
static void ata_pio_stat64(void) {
    if (g_ata_pio_sectors < g_ata_pio_next_mark) return;
    g_ata_pio_next_mark += 2048;
    dbg64_line_begin64();
    dbg64_str("[ATA64] pio stat cmds=");
    dbg64_dec(g_ata_pio_cmds);
    dbg64_str(" sectors=");
    dbg64_dec(g_ata_pio_sectors);
    dbg64_str(" drq_cyc=");
    dbg64_dec(g_ata_pio_cyc_drq);
    dbg64_str(" data_cyc=");
    dbg64_dec(g_ata_pio_cyc_data);
    dbg64_str(" polls=");
    dbg64_dec(g_ata_pio_polls);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ v0.14.2：READ MULTIPLE（0xC4 + SET MULTIPLE 0xC6）====================
// 为什么改这里（有实测依据，不是猜）：
//   [ATA64] pio stat 的分解显示，PIO 读的时间 **92.6% 花在等 DRQ**（drq_cyc 45.49e9 vs
//   data_cyc 3.62e9），也就是"每 512 B 一次的设备握手"，端口搬运只占 7.4%。
//   把批大小从 32 扇区加到 128 扇区（vfs64）反而更慢（copy_ms 16125 -> 17814/18433），
//   证明**命令条数不是瓶颈、每扇区握手才是**。ATA 的标准解法是 READ MULTIPLE：
//   SET MULTIPLE MODE 告诉盘"每次 DRQ 交 N 个扇区"，READ MULTIPLE 之后 DRQ 次数变成
//   扇区数 / N。N=32 时浏览器装载（5,648 扇区）的握手从 5,648 次降到 177 次。
// 安全设计（这条路径读的是**引导盘**，所以必须能自己失败、自己退回去）：
//   ① 每块盘第一次读时做一次**自校验**：同一段 LBA 先用 READ MULTIPLE 读到 A、再用经典
//      READ SECTORS 读到 B，memcmp 全等才启用；不等/命令错/没 DRQ -> 该盘永久退回经典 PIO
//      （状态 2），并行打点 `[ATA64] multi off …`，行为与改动前逐字节相同。
//   ② 只影响**读**；写路径（ata_pio_write_once）一个字节都没动 —— SET MULTIPLE 只作用于
//      READ MULTIPLE 命令，不影响 READ/WRITE SECTORS 的语义。
//   ③ 打点 `[ATA64] multi on drive= block= verify=ok cyc=…` / `multi off drive= reason=`。
#define ATA64_MULTI_SECTORS 32u
static uint8_t g_ata_multi_state[4];                       // 0=未试 1=已启用 2=不可用
static uint8_t g_ata_multi_a64[ATA64_MULTI_SECTORS * 512u]; // 自校验：READ MULTIPLE 目标
static uint8_t g_ata_multi_b64[ATA64_MULTI_SECTORS * 512u]; // 自校验：经典 PIO 目标

// DRQ 等待 + 数据搬运（两种模式共用）：blk=1 = 经典 PIO（每扇区一次握手），
// blk=N = READ MULTIPLE（每 N 扇区一次握手）。第一个块仍走 IRQ 路径（命令完成中断）。
static bool ata_pio_blocks64(int drive, uint32_t count, uint32_t blk, void* buf) {
    const uint16_t io = base_port(drive);
    uint16_t* p = (uint16_t*)buf;
    int first = 1;
    for (uint32_t done = 0; done < count; ) {
        uint32_t n = count - done;
        if (n > blk) n = blk;
        const uint64_t t0 = ata_rdtsc64();
        const bool drq_ok = first ? ata_wait_drq_irq(drive) : ata_wait_drq(drive);
        const uint64_t t1 = ata_rdtsc64();
        g_ata_pio_cyc_drq += (t1 - t0);
        g_ata_pio_polls   += ata64_dbg_polls;
        first = 0;
        if (!drq_ok) {
            ata64_dbg_err = inb((uint16_t)(io + 1));
            return false;
        }
        /* 一条 rep insw 搬完 n 个扇区（经典 PIO 时 n 恒为 1） */
        ata_pio_read64(io, p, n * 256u);
        g_ata_pio_cyc_data += ata_rdtsc64() - t1;
        p += n * 256u;
        done += n;
    }
    return true;
}

// SET MULTIPLE MODE：告诉盘每次 DRQ 交 block 个扇区（对 READ MULTIPLE 生效）
static bool ata_pio_setmulti(int drive, uint32_t block) {
    const uint16_t io = base_port(drive);
    outb((uint16_t)(io + 6), (uint8_t)drive_select(drive));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) return false;
    outb((uint16_t)(io + 1), 0);
    outb((uint16_t)(io + 2), (uint8_t)block);              // 扇区数寄存器 = 块大小
    outb((uint16_t)(io + 3), 0);
    outb((uint16_t)(io + 4), 0);
    outb((uint16_t)(io + 5), 0);
    outb((uint16_t)(io + 7), 0xC6);                        // SET MULTIPLE MODE
    // ★ 本轮踩坑：第一版在这里调 ata_wait_done_irq()（等"完成中断 + BSY=0 + DRQ=0"），
    //   结果 QEMU 上这条无数据命令被**判成失败**（串口只有 `multi off reason=setmulti`）。
    //   无数据命令本来就该只等 BSY=0；DRQ/中断语义不适用。改成轮询 + 读错误寄存器。
    if (!ata_wait_ready(drive)) return false;
    const uint8_t err = inb((uint16_t)(io + 1));
    ata64_dbg_err = err;
    ata64_dbg_st[7] = inb((uint16_t)(io + 7));
    if (err & 0x04) return false;                          // ABRT（设备不支持/参数错）
    if (ata64_dbg_st[7] & 0x01) return false;              // ERR
    return true;
}

// 一条 READ MULTIPLE 命令的完整执行（发命令 + 搬数据 + 收尾），供自校验使用
static bool ata_pio_multi_read64(int drive, uint32_t lba, uint32_t count, void* buf) {
    const uint16_t io = base_port(drive);
    outb((uint16_t)(io + 6), (uint8_t)(drive_select(drive) | ((lba >> 24) & 0x0F)));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) return false;
    outb((uint16_t)(io + 1), 0);
    outb((uint16_t)(io + 2), (uint8_t)count);
    outb((uint16_t)(io + 3), (uint8_t)(lba & 0xFF));
    outb((uint16_t)(io + 4), (uint8_t)((lba >> 8) & 0xFF));
    outb((uint16_t)(io + 5), (uint8_t)((lba >> 16) & 0xFF));
    ata64_irq_arm(drive);
    outb((uint16_t)(io + 7), 0xC4);                        // READ MULTIPLE
    for (int i = 0; i < 8; i++) {                          // 与 READ 同款：采 8 次状态
        ata64_dbg_st[i] = inb((uint16_t)(io + 7));
        for (volatile int k = 0; k < 2000; k++) { }
    }
    {   // 命令错（ABRT=0x04）与 ERR 位都要拦：QEMU 上不支持的命令只置 ABRT
        const uint8_t merr = inb((uint16_t)(io + 1));
        ata64_dbg_err = merr;
        if ((merr & 0x04) || (ata64_dbg_st[7] & 0x01)) return false;
    }
    if (!ata_pio_blocks64(drive, count, ATA64_MULTI_SECTORS, buf)) return false;
    return ata_wait_done_irq(drive);
}

// 单个驱动器的自校验：同一段 LBA 两种命令读，逐字节相等才启用。返回 1 = 可用。
static int ata_multi_probe64(int drive, uint32_t lba, uint32_t count) {
    uint32_t n = count;
    if (n < 2) { ata64_multi_reason64 = 1; return 0; }     // 1 = too-small
    if (n > ATA64_MULTI_SECTORS) n = ATA64_MULTI_SECTORS;
    const uint64_t t0 = ata_rdtsc64();
    if (!ata_pio_setmulti(drive, ATA64_MULTI_SECTORS)) { ata64_multi_reason64 = 2; return 0; }
    if (!ata_pio_multi_read64(drive, lba, n, g_ata_multi_a64)) { ata64_multi_reason64 = 3; return 0; }
    if (!ata_pio_read_once(drive, lba, n, g_ata_multi_b64))     { ata64_multi_reason64 = 4; return 0; }
    const uint32_t bytes = n * 512u;
    for (uint32_t i = 0; i < bytes; i++) {
        if (g_ata_multi_a64[i] != g_ata_multi_b64[i]) { ata64_multi_reason64 = 5; return 0; }
    }
    const uint64_t t1 = ata_rdtsc64();
    dbg64_line_begin64();
    dbg64_str("[ATA64] multi on drive=");
    dbg64_dec((uint64_t)(uint32_t)drive);
    dbg64_str(" block=");
    dbg64_dec(ATA64_MULTI_SECTORS);
    dbg64_str(" verify=ok n=");
    dbg64_dec(n);
    dbg64_str(" cyc=");
    dbg64_dec(t1 - t0);
    dbg64_nl();
    dbg64_line_end64();
    return 1;
}

static void ata_multi_off_log64(int drive) {
    dbg64_line_begin64();
    dbg64_str("[ATA64] multi off drive=");
    dbg64_dec((uint64_t)(uint32_t)drive);
    dbg64_str(" reason=");
    dbg64_str(ata64_multi_reason64 == 1 ? "too-small"
             : ata64_multi_reason64 == 2 ? "setmulti"
             : ata64_multi_reason64 == 3 ? "read-multi"
             : ata64_multi_reason64 == 4 ? "read-pio"
             : "mismatch");
    dbg64_str(" err=");
    dbg64_dec((uint64_t)(uint32_t)ata64_dbg_err);
    dbg64_str(" st7=");
    dbg64_dec((uint64_t)(uint32_t)(uint8_t)ata64_dbg_st[7]);
    dbg64_str(" -> classic-pio");
    dbg64_nl();
    dbg64_line_end64();
}
// ---------------- READ（单条 PATA PIO 命令；count 1..128）----------------
// ★ 不变量：本函数只允许 1..128 —— 由 ata64_read 的分块循环保证（见上面的总说明）。
static bool ata_pio_read_once(int drive, uint32_t lba, uint32_t count, void* buf) {
    const uint16_t io = base_port(drive);
    // ★ 踩坑记录：必须**先选盘再等状态**。状态寄存器反映的是"当前选中的驱动器"，
    //   而前一次操作（枚举循环/另一个驱动器的命令）会把别的驱动器留在选中状态：
    //   如果那个驱动器不存在，读到的状态是 0x00，会被误判成"这个驱动器没设备"。
    //   实测症状：光盘引导下目标盘是 0 号盘、1 号位空 → 新建分区时报"读 LBA0 失败"。
    outb((uint16_t)(io + 6), (uint8_t)(drive_select(drive) | ((lba >> 24) & 0x0F)));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) { ata64_dbg_reason = 1; return false; }
    outb((uint16_t)(io + 1), 0);                       // 特性寄存器
    outb((uint16_t)(io + 2), (uint8_t)count);
    outb((uint16_t)(io + 3), (uint8_t)(lba & 0xFF));
    outb((uint16_t)(io + 4), (uint8_t)((lba >> 8) & 0xFF));
    outb((uint16_t)(io + 5), (uint8_t)((lba >> 16) & 0xFF));
    ata64_irq_arm(drive);                              // 清完成标志（避免 stale IRQ 误判）
    // ★ v0.14.2：这块盘自校验通过 READ MULTIPLE 时用 0xC4（每 32 扇区一次 DRQ），
    //   否则 0x20 经典 READ SECTORS（每扇区一次 DRQ）—— 两者都走下面同一个块循环。
    const bool use_multi = (drive >= 0 && drive < 4 && g_ata_multi_state[drive] == 1);
    outb((uint16_t)(io + 7), use_multi ? 0xC4 : 0x20);  // READ MULTIPLE / READ SECTORS

    // 诊断：命令发出后立刻采 8 次状态，看设备到底进了哪个状态
    // （0x80=BSY, 0x40=RDY, 0x20=DF, 0x08=DRQ, 0x01=ERR）
    for (int i = 0; i < 8; i++) {
        ata64_dbg_st[i] = inb((uint16_t)(io + 7));
        for (volatile int k = 0; k < 2000; k++) { }
    }
    ata64_dbg_err = inb((uint16_t)(io + 1));           // 错误寄存器

    // ★ v0.14.2：等待 + 搬运都挪进 ata_pio_blocks64（blk=1 时与改动前逐字节等价）
    if (!ata_pio_blocks64(drive, count, use_multi ? ATA64_MULTI_SECTORS : 1u, buf)) return false;
    g_ata_pio_cmds++;
    g_ata_pio_sectors += count;
    ata_pio_stat64();

    // 读命令收尾：等完成中断（BSY=0 且 DRQ=0）再返回 —— 不把"完成 IRQ"留给下一条命令。
    // 否则两条命令的中断会被"完成标志只有一个"折叠成一次，白等一个超时窗口（实测踩过）。
    if (!ata_wait_done_irq(drive)) return false;
    return true;
}

// READ 对外入口：分派 + 分块 + 每块重试（语义与改动前一致；>128 扇区不再被 8 位寄存器截断）
// ★ W3 第四批诊断：读入口一次性打点（前 8 条）+ "drive 4..7 空洞" 分支打点。
//   `rprobe=1` 这个串同时充当"新内核确实在跑"的标记 —— 上一轮因为打点只在失败时打，
//   结果既证明不了失败点、也证明不了内核版本，白跑一轮。
static int g_ata_read_note64 = 0;
static void ata_read_note64(const char* why, int drive, uint32_t lba, uint32_t count) {
    if (g_ata_read_note64 >= 8) return;
    g_ata_read_note64++;
    dbg64_line_begin64();
    dbg64_str("[ATA64] read ");
    dbg64_str(why);
    dbg64_str(" drive=");
    dbg64_dec((uint64_t)(uint32_t)drive);
    dbg64_str(" lba=");
    dbg64_dec(lba);
    dbg64_str(" cnt=");
    dbg64_dec(count);
    dbg64_str(" drives=");
    dbg64_dec((uint64_t)(uint32_t)ata64_drive_count64());
    dbg64_str(" ahci_base=8 rprobe=1");
    dbg64_nl();
    dbg64_line_end64();
}

bool ata64_read(int drive, uint32_t lba, uint32_t count, void* buf) {
    if (count != 0 &&
        !ata64_range_ok64(drive, lba, count, "read",
                          (uint64_t)(uintptr_t)__builtin_return_address(0))) return false;
    ata_read_note64("enter", drive, lba, count);
    // ★ 分派：驱动器号 24.. -> USB 存储（★ 批次 O：BOT + READ(10)，内部按 ≤8 扇区分块）；
    //          16.. -> NVMe 命名空间读（内部按 128 扇区分块）；
    //          8..15 -> AHCI(SATA) DMA 读（LBA48）
#ifdef ATA64_HAVE_USB64
    if (drive >= ATA64_USB_BASE) return ata64_usb_read(drive - ATA64_USB_BASE, lba, count, buf);
#endif
    if (drive >= ATA64_NVME_BASE) return nvme64_read64(drive - ATA64_NVME_BASE, lba, count, buf);
    if (drive >= ATA64_AHCI_BASE) return ahci64_read64(drive - ATA64_AHCI_BASE, lba, count, buf);
    if (drive < 0 || drive > 3) { ata_read_note64("SKIP-drive-gap", drive, lba, count); return false; }
    if (count == 0) return true;
    // ★ v0.14.2：每块盘**第一次"够大"的读**时做一次 READ MULTIPLE 自校验（同一段 LBA 两种命令对拍）。
    //   失败就永久退回经典 PIO 并打点 —— 引导盘上这条路径必须能自己失败、自己退回。
    //   ★ 踩坑（本轮实测）：第一版把"读太小（count<4）"也当成失败并锁死 state=2，
    //     于是**引导期第一次读是 cnt=1 的超级块**，多扇区命令一次都没启用过
    //     （串口只有 `[ATA64] multi off drive=0 reason=too-small`）。太小就**不判**、保持未试。
    if (g_ata_multi_state[drive] == 0 && count >= 4) {
        g_ata_multi_state[drive] = 2;                  // 安全默认：先当作不可用
        if (ata_multi_probe64(drive, lba, count)) g_ata_multi_state[drive] = 1;
        else ata_multi_off_log64(drive);
    }
    uint8_t* p = (uint8_t*)buf;
    for (uint32_t done = 0; done < count; ) {
        uint32_t n = count - done;
        if (n > ATA64_PIO_MAX_SECTORS) n = ATA64_PIO_MAX_SECTORS;
        bool ok = false;
        for (int t = 0; t < ATA64_PIO_RETRY && !ok; t++) {
            ok = ata_pio_read_once(drive, lba + done, n, p + (uint32_t)done * 512u);
        }
        if (!ok) return false;
        done += n;
    }
    return true;
}

// ---------------- WRITE（单条 PATA PIO 命令；count 1..128）----------------
// ★ 不变量：本函数只允许 1..128 —— 由 ata64_write 的分块循环保证（见上面的总说明）。
static bool ata_pio_write_once(int drive, uint32_t lba, uint32_t count, const void* buf) {
    const uint16_t io = base_port(drive);
    // 同 ata64_read：先选盘再等状态
    outb((uint16_t)(io + 6), (uint8_t)(drive_select(drive) | ((lba >> 24) & 0x0F)));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) { ata64_dbg_reason = 1; return false; }
    outb((uint16_t)(io + 1), 0);
    outb((uint16_t)(io + 2), (uint8_t)count);
    outb((uint16_t)(io + 3), (uint8_t)(lba & 0xFF));
    outb((uint16_t)(io + 4), (uint8_t)((lba >> 8) & 0xFF));
    outb((uint16_t)(io + 5), (uint8_t)((lba >> 16) & 0xFF));
    ata64_irq_arm(drive);                              // 清完成标志（避免 stale IRQ 误判）
    outb((uint16_t)(io + 7), 0x30);                    // WRITE SECTORS

    const uint16_t* p = (const uint16_t*)buf;
    for (uint32_t s = 0; s < count; s++) {
        // ★ v0.7.9：同读路径（第一个扇区 IRQ，其后有界自旋）
        // ★ v0.12.12：**实测结论 = 保留 IRQ 路径**。改成纯轮询（ata_wait_drq）2,000,000 次上限）
        //   反而更慢（load_ms 17936 -> 20948，copy_cyc 33.2e9 -> 40.3e9）：这条 PIO 路径**每个扇区都需要 IRQ 握手**，纯轮询拿不到 DRQ 只会空转。
        const bool drq_ok = (s == 0) ? ata_wait_drq_irq(drive) : ata_wait_drq(drive);
        if (!drq_ok) return false;
        /* ★ v0.12.14：一条 rep outsw 写完一个扇区 */
        ata_pio_write64(io, p, 256);
        p += 256;
        ata_delay(drive);
        // 最后一个扇区之后由下面统一等 flush
    }
    // 等写完成（BSY=0 且 DRQ=0）
    if (!ata_wait_done_irq(drive)) return false;   // 中断唤醒；超时自动回退轮询
    return true;
}

// WRITE 对外入口：分派 + 分块 + 每块重试（语义与改动前一致；>128 扇区不再被 8 位寄存器截断）
// ★ 批次 O / ★ P8 / ★ 本轮（EHCI）：驱动器号 24.. 按"usb64 门面（UHCI + EHCI）" + xHCI 两段分派：
//   * 门面段（usb64_msc_write64）-> UHCI 的 U 盘或 **EHCI 的 U 盘**（**真写**：BOT + WRITE(10) +
//     写后读回校验 + 越界拒绝；由门面按索引选主控，见 kernel/usb64.cpp）；
//   * xHCI 段（k >= usb64_msc_count64()）-> 本批仍只读：直接返回 false 并打点（绝不假装成功）。
//   非 USB 驱动器号：**原样**走 NVMe/AHCI/PATA 三条既有写路径（一行都没改）。
bool ata64_write(int drive, uint32_t lba, uint32_t count, const void* buf) {
    if (count != 0 &&
        !ata64_range_ok64(drive, lba, count, "write",
                          (uint64_t)(uintptr_t)__builtin_return_address(0))) return false;
#ifdef ATA64_HAVE_USB64
static uint32_t g_ata_usb_wlogs = 0;                 // [USBST] write drive=.. 成功行的打点上限（防刷屏）
    if (drive >= ATA64_USB_BASE) {
        const int k = drive - ATA64_USB_BASE;
        const int u = usb64_msc_count64();
        if (k < u) {
            const bool ok = usb64_msc_write64(k, lba, count, buf);
            if (!ok) {
                dbg64_line_begin64();
                dbg64_str("[USBST] write FAILED drive=");
                dbg64_dec((uint64_t)drive);
                dbg64_str(" lba=");
                dbg64_dec((uint64_t)lba);
                dbg64_str(" count=");
                dbg64_dec((uint64_t)count);
                dbg64_str(" reason=");
                dbg64_str(usb64_msc_last_reason64());
                dbg64_nl();
                dbg64_line_end64();
            } else if (g_ata_usb_wlogs < 32u) {
                g_ata_usb_wlogs++;
                dbg64_line_begin64();
                dbg64_str("[USBST] write drive=");
                dbg64_dec((uint64_t)drive);
                dbg64_str(" lba=");
                dbg64_dec((uint64_t)lba);
                dbg64_str(" count=");
                dbg64_dec((uint64_t)count);
                dbg64_str(" ok (USB storage BOT, verified)");
                dbg64_nl();
                dbg64_line_end64();
            }
            return ok;
        }
        dbg64_line_begin64();
        dbg64_str("[USBST] write refused (xHCI storage is read-only in this batch) drive=");
        dbg64_dec((uint64_t)drive);
        dbg64_str(" lba=");
        dbg64_dec((uint64_t)lba);
        dbg64_str(" count=");
        dbg64_dec((uint64_t)count);
        dbg64_nl();
        dbg64_line_end64();
        (void)buf;
        return false;
    }
#endif
    // ★ 分派同 ata64_read：16.. -> NVMe、8..15 -> AHCI(SATA) DMA 写
    if (drive >= ATA64_NVME_BASE) return nvme64_write64(drive - ATA64_NVME_BASE, lba, count, buf);
    if (drive >= ATA64_AHCI_BASE) return ahci64_write64(drive - ATA64_AHCI_BASE, lba, count, buf);
    if (count == 0) return true;
    const uint8_t* p = (const uint8_t*)buf;
    for (uint32_t done = 0; done < count; ) {
        uint32_t n = count - done;
        if (n > ATA64_PIO_MAX_SECTORS) n = ATA64_PIO_MAX_SECTORS;
        bool ok = false;
        for (int t = 0; t < ATA64_PIO_RETRY && !ok; t++) {
            ok = ata_pio_write_once(drive, lba + done, n, p + (uint32_t)done * 512u);
        }
        if (!ok) return false;
        done += n;
    }
    return true;
}

// ==================== v0.10.1: FLUSH CACHE（PATA 侧）====================
// 命令本身没有扇区数、没有数据：选盘 -> 等 BSY=0 -> 发命令 -> 等 BSY=0 且 DRQ=0。
// 等待与读写同一条路径（IRQ14 优先 + 160ms 有界超时回退轮询），所以既不会漏掉"只来中断不置 DRQ"
// 的完成方式，也不会挂死。ERR 位（0x01）一律当失败（老盘收 0xEA 会回 ABRT，由调用方回退 0xE7）。
static bool ata_pio_flush_once(int drive, uint8_t cmd) {
    const uint16_t io = base_port(drive);
    outb((uint16_t)(io + 6), (uint8_t)drive_select(drive));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) { ata64_dbg_reason = 1; return false; }
    ata64_irq_arm(drive);                       // 清完成标志（别把上一条命令的 IRQ 当自己）
    outb((uint16_t)(io + 7), cmd);
    return ata_wait_done_irq(drive);
}

static int g_ata64_flush_logs = 0;               // [ATA64] flush 行预算（防刷屏）
bool ata64_flush64(int drive) {
    bool ok = false;
    const char* path = "pata";
    const char* why  = "";
    if (drive >= ATA64_USB_BASE) {
        path = "usb"; why = "no-sync-cache-command-in-this-build";
    } else if (drive >= ATA64_NVME_BASE) {
        path = "nvme";
        ok = nvme64_flush64(drive - ATA64_NVME_BASE);
        if (!ok) why = "nvme-failed";
    } else if (drive >= ATA64_AHCI_BASE) {
        path = "ahci";
        ok = ahci64_flush64(drive - ATA64_AHCI_BASE);
        if (!ok) why = "ahci-failed";
    } else if (drive >= 0 && drive < 4) {
        path = "pata";
        ok = ata_pio_flush_once(drive, 0xEA);            // FLUSH CACHE EXT 先试
        if (!ok) ok = ata_pio_flush_once(drive, 0xE7);   // 老盘回退 FLUSH CACHE
        if (!ok) why = "pata-flush-failed";
    } else {
        path = "none"; why = "nodrive";                   // 4..7 是保留空洞（负向对照走这里）
    }
    if (g_ata64_flush_logs < 40) {
        g_ata64_flush_logs++;
        dbg64_line_begin64();
        dbg64_str("[ATA64] flush drive=");
        dbg64_dec((uint64_t)(uint32_t)drive);
        dbg64_str(ok ? " ok path=" : " failed path=");
        dbg64_str(path);
        if (!ok) { dbg64_str(" reason="); dbg64_str(why); }
        dbg64_nl();
        dbg64_line_end64();
    }
    return ok;
}

void ata64_flush_all64(const char* why) {
    const int n = ata64_drive_count64();
    int present = 0, okc = 0, failc = 0;
    for (int i = 0; i < n; i++) {
        const int d = ata64_slot_to_drive64(i);
        if (d < 0) continue;
        // 只刷"确实有盘"的槽：PATA 的 0..3 是**恒定枚举**的四个位置，真机上常常一个都没有，
        // 拿它们去刷只会得到 4 条"失败"噪音。identify 是只读的，关机/重启前做一次很便宜。
        DiskInfo di;
        if (!ata64_identify(d, &di) || !di.present || di.atapi) continue;
        present++;
        if (ata64_flush64(d)) okc++; else failc++;
    }
    dbg64_line_begin64();
    dbg64_str("[ATA64] flush all why=");
    dbg64_str(why ? why : "?");
    dbg64_str(" drives=");
    dbg64_dec((uint64_t)(uint32_t)present);
    dbg64_str(" ok=");
    dbg64_dec((uint64_t)(uint32_t)okc);
    dbg64_str(" fail=");
    dbg64_dec((uint64_t)(uint32_t)failc);
    dbg64_nl();
    dbg64_line_end64();
}

bool ata64_read_sector (int drive, uint32_t lba, void* buf)             { return ata64_read(drive, lba, 1, buf); }

// ==================== 读路径诊断记录 ====================
// 读失败时把"看到的状态序列"和错误寄存器留下来，供上层打印。
// （踩坑记录：不加这个只能看到"读失败"三个字，无法区分 ERR / 超时 / 状态不对。）
volatile uint8_t ata64_dbg_st[8];
volatile uint8_t ata64_dbg_err = 0;
volatile uint32_t ata64_dbg_polls = 0;
volatile uint8_t ata64_dbg_reason = 0;   // 1=wait_ready 失败 2=ERR 3=DRQ 超时
bool ata64_write_sector(int drive, uint32_t lba, const void* buf)        { return ata64_write(drive, lba, 1, buf); }

// ==================== 诊断：把 4 个驱动器的原始寄存器值打出来 ====================
// 用途：识别失败时区分"设备不存在" / "端口序列不对" / "轮询逻辑有问题"。
void ata64_diag() {
    for (int d = 0; d < 4; d++) {
        const uint16_t io = base_port(d);
        const uint8_t st_idle = inb((uint16_t)(io + 7));

        outb((uint16_t)(io + 6), drive_select(d));
        ata_delay(d);
        const uint8_t st_sel = inb((uint16_t)(io + 7));

        outb((uint16_t)(io + 2), 0);
        outb((uint16_t)(io + 3), 0);
        outb((uint16_t)(io + 4), 0);
        outb((uint16_t)(io + 5), 0);
        outb((uint16_t)(io + 7), 0xEC);
        const uint8_t st_cmd = inb((uint16_t)(io + 7));

        for (uint32_t i = 0; i < 200000; i++) {
            if (!(inb((uint16_t)(io + 7)) & 0x80)) break;
        }
        const uint8_t st_done = inb((uint16_t)(io + 7));
        const uint8_t mid = inb((uint16_t)(io + 4));
        const uint8_t hi  = inb((uint16_t)(io + 5));

        dbg64_str("[ATA] drive="); dbg64_dec(d);
        dbg64_str(" io=0x");      dbg64_hex64(io);
        dbg64_str(" st_idle=");   dbg64_hex64(st_idle);
        dbg64_str(" st_sel=");    dbg64_hex64(st_sel);
        dbg64_str(" st_cmd=");    dbg64_hex64(st_cmd);
        dbg64_str(" st_done=");   dbg64_hex64(st_done);
        dbg64_str(" mid=");       dbg64_hex64(mid);
        dbg64_str(" hi=");        dbg64_hex64(hi);
        dbg64_nl();
    }
}

// ==================== ATAPI（光驱）====================
// 现场记录（出错时打印）
volatile uint8_t  ata64_cd_stage = 0;   // 1=选盘 2=写字节计数 3=发 PACKET 4=写 CDB 5=读数据 6=收尾
volatile uint8_t  ata64_cd_err = 0;
volatile uint8_t  ata64_cd_st = 0;

// ATAPI 的驱动器选择字节用 0xA0/0xB0（bit6 那位对 ATAPI 无意义，
// 但实测设备对 0xE0 的接受度不统一，按规范用 0xA0/0xB0 最稳）
static inline uint8_t atapi_drive_select(int drive) {
    return (uint8_t)(0xA0 | ((drive & 1) ? 0x10 : 0x00));
}

// 等 BSY=0 且 DRQ=0（发 PACKET 之前的必检条件）
static bool atapi_wait_ready_no_drq(int drive) {
    const uint16_t io = base_port(drive);
    for (uint32_t spin = 0; spin < 2000000; spin++) {
        const uint8_t st = inb((uint16_t)(io + 7));
        ata64_cd_st = st;
        if (st & 0x01) { ata64_cd_stage = 0xA1; ata64_cd_err = inb((uint16_t)(io + 1)); return false; }
        if (!(st & 0x80) && !(st & 0x08)) return true;   // BSY=0 DRQ=0
    }
    ata64_cd_stage = 0xA2;
    return false;
}

// 发一个 PACKET 命令：cdb 12 字节，期望从数据口读 bytes 字节（PIO）
static bool atapi_packet(int drive, const uint8_t* cdb, void* buf, uint32_t bytes) {
    const uint16_t io = base_port(drive);

    // ★ 先选盘再等状态（状态寄存器反映"当前选中的驱动器"；枚举循环会把空的光驱
    //   从盘留在选中状态，此时读到的 0x00 会被误判成"没设备"——实测踩过）。
    outb((uint16_t)(io + 6), atapi_drive_select(drive));
    ata_delay(drive);
    ata64_cd_stage = 1;
    if (!ata_wait_ready(drive)) { ata64_cd_stage = 0xE1; return false; }

    // 字节计数上限（PIO 传输长度，低/高 8 位在 0x1F4/0x1F5）
    ata64_cd_stage = 2;
    outb((uint16_t)(io + 1), 0);                      // 特性寄存器清零（PACKET 的 overlap 位）
    outb((uint16_t)(io + 4), (uint8_t)(bytes & 0xFF));
    outb((uint16_t)(io + 5), (uint8_t)((bytes >> 8) & 0xFF));
    if (!atapi_wait_ready_no_drq(drive)) return false;

    // 发 PACKET 命令，并立刻采状态做诊断（能区分"当场被 ABRT"还是"慢慢超时"）
    ata64_cd_stage = 3;
    outb((uint16_t)(io + 7), 0xA0);
    const uint8_t s0 = inb((uint16_t)(io + 7));
    const uint8_t s1 = inb((uint16_t)(io + 7));
    const uint8_t s2 = inb((uint16_t)(io + 7));
    dbg64_str("[CD] PACKET 后 st0=0x");
    dbg64_hex64(s0);
    dbg64_str(" st1=0x");
    dbg64_hex64(s1);
    dbg64_str(" st2=0x");
    dbg64_hex64(s2);
    dbg64_str(" lba_lo=0x");
    dbg64_hex64(inb((uint16_t)(io + 3)));
    dbg64_nl();
    if (!ata_wait_drq(drive)) {
        ata64_cd_stage = 0xE3;
        ata64_cd_st = inb((uint16_t)(io + 7));        // 记下真实状态（bit0=ERR）
        ata64_cd_err = inb((uint16_t)(io + 1));
        dbg64_str("[CD] PACKET 后等 DRQ 失败 st=0x");
        dbg64_hex64(ata64_cd_st);
        dbg64_str(" err=0x");
        dbg64_hex64(ata64_cd_err);
        dbg64_str(" feat=0x");
        dbg64_hex64(inb((uint16_t)(io + 1)));
        dbg64_str(" cyllo=0x");
        dbg64_hex64(inb((uint16_t)(io + 4)));
        dbg64_str(" cylhi=0x");
        dbg64_hex64(inb((uint16_t)(io + 5)));
        dbg64_nl();
        return false;
    }

    // 写 12 字节 CDB（6 个字，小端）
    ata64_cd_stage = 4;
    for (int i = 0; i < 6; i++) {
        const uint16_t w = (uint16_t)cdb[i * 2] | (uint16_t)((uint16_t)cdb[i * 2 + 1] << 8);
        outw(io, w);
    }

    // 收数据：每轮 DRQ 搬 512 字节
    ata64_cd_stage = 5;
    uint16_t* p = (uint16_t*)buf;
    uint32_t left = bytes;
    while (left > 0) {
        if (!ata_wait_drq(drive)) { ata64_cd_stage = 0xE5; ata64_cd_err = inb((uint16_t)(io + 1)); return false; }
        uint32_t chunk = (left < 512) ? left : 512;
        for (uint32_t i = 0; i < chunk / 2; i++) *p++ = inw(io);
        left -= chunk;
        ata_delay(drive);
    }

    // 收尾：等 BSY=0 且 DRQ=0（命令真正结束）
    ata64_cd_stage = 6;
    for (uint32_t spin = 0; spin < 2000000; spin++) {
        const uint8_t st = inb((uint16_t)(io + 7));
        ata64_cd_st = st;
        if (st & 0x01) { ata64_cd_stage = 0xE6; ata64_cd_err = inb((uint16_t)(io + 1)); return false; }
        if (!(st & 0x80) && !(st & 0x08)) { ata64_cd_stage = 0; return true; }
    }
    ata64_cd_stage = 0xE7;
    return false;
}

bool ata64_atapi_read(int drive, uint32_t cd_lba, uint32_t sectors, void* buf) {
    uint8_t* out = (uint8_t*)buf;
    for (uint32_t s = 0; s < sectors; s++) {
        // READ(10)：CDB[0]=0x28, LBA 在 [2..5] 大端, 传输长度在 [7..8] 大端
        const uint32_t lba = cd_lba + s;
        uint8_t cdb[12];
        cdb[0] = 0x28;
        cdb[1] = 0;
        cdb[2] = (uint8_t)((lba >> 24) & 0xFF);
        cdb[3] = (uint8_t)((lba >> 16) & 0xFF);
        cdb[4] = (uint8_t)((lba >> 8) & 0xFF);
        cdb[5] = (uint8_t)(lba & 0xFF);
        cdb[6] = 0;
        cdb[7] = 0;            // 传输长度 1 个扇区（高字节）
        cdb[8] = 1;            // 低字节
        cdb[9] = 0; cdb[10] = 0; cdb[11] = 0;
        if (!atapi_packet(drive, cdb, out, 2048)) {
            // ★ 踩坑记录（QEMU 实测）：别的驱动器上的命令会把 IDE 状态机留在
            //   不利状态，随后 PACKET 可能被当场 ABRT（st=0x41 / err=0x04）。
            //   重发一次 IDENTIFY PACKET DEVICE 归位设备状态，再重试同一扇区。
            DiskInfo tmp;
            const bool reid = ata64_atapi_identify(drive, &tmp);
            if (reid && atapi_packet(drive, cdb, out, 2048)) {
                dbg64_str("[CD] 重新识别后恢复读取 lba=");
                dbg64_dec(lba);
                dbg64_nl();
                out += 2048;
                continue;
            }
            dbg64_str("[CD] ATAPI 读失败 lba=");
            dbg64_dec(lba);
            dbg64_str(" stage=0x");
            dbg64_hex64(ata64_cd_stage);
            dbg64_str(" err=0x");
            dbg64_hex64(ata64_cd_err);
            dbg64_str(" st=0x");
            dbg64_hex64(ata64_cd_st);
            dbg64_nl();
            return false;
        }
        out += 2048;
    }
    return true;
}

bool ata64_atapi_identify(int drive, DiskInfo* out) {
    out->present = false;
    out->atapi = false;
    out->sectors = 0;
    out->model[0] = 0;

    const uint16_t io = base_port(drive);
    // ★ 踩坑记录：必须**先选盘再看状态**。状态寄存器反映的是"当前选中的驱动器"，
    //   选盘前读到的 0x00（总线浮空）会被当成"这个驱动器号没有设备"，于是
    //   整个 ATAPI 识别在第一步就返回了 —— 实测就是这样错过光驱的。
    outb((uint16_t)(io + 6), atapi_drive_select(drive));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) return false;

    outb((uint16_t)(io + 2), 0);
    outb((uint16_t)(io + 3), 0);
    outb((uint16_t)(io + 4), 0);
    outb((uint16_t)(io + 5), 0);
    outb((uint16_t)(io + 7), 0xA1);                 // IDENTIFY PACKET DEVICE

    if (!ata_wait_ready(drive)) return false;       // 等 BSY 落
    uint8_t st = inb((uint16_t)(io + 7));
    // 判据：硬盘收到 0xA1 会 ABRT（ERR=1，且没有数据）；ATAPI 会准备好 256 字数据。
    // （不要用 LBA mid/high 的 0x14/0xEB 签名判断：进入数据相位后那两个端口读的是数据。）
    if (st & 0x01) return false;
    if (!(st & 0x08) && !ata_wait_drq(drive)) return false;

    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(io);
    // 数据必须全部读走（否则设备会认为传输未完成，下一条命令报 ABRT）

    out->present = true;
    out->atapi = true;
    for (int i = 0; i < 20; i++) {
        out->model[i * 2]     = (char)(id[27 + i] >> 8);
        out->model[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    out->model[40] = 0;
    for (int i = 39; i >= 0 && out->model[i] == ' '; i--) out->model[i] = 0;
    out->sectors = 0;                                // 光驱容量靠 READ CAPACITY，这里不查
    return true;
}

bool ata64_atapi_selftest(int* out_drive) {
    static uint8_t sec[2048];
    for (int d = 0; d < 4; d++) {
        DiskInfo di;
        if (!ata64_atapi_identify(d, &di) || !di.atapi) continue;
        // ISO9660 主卷描述符在光盘 LBA 16，开头是 01 'C' 'D' '0' '0' '1'
        if (!ata64_atapi_read(d, 16, 1, sec)) {
            dbg64_str("[CD] ATAPI 存在但读 LBA16 失败 drive=");
            dbg64_dec(d);
            dbg64_nl();
            continue;
        }
        const bool ok = (sec[0] == 0x01 && sec[1] == 'C' && sec[2] == 'D' &&
                         sec[3] == '0' && sec[4] == '0' && sec[5] == '1');
        dbg64_str("[CD] atapi drive=");
        dbg64_dec(d);
        dbg64_str(" model=");
        dbg64_str(di.model);
        dbg64_str(" pvd=");
        for (int i = 0; i < 6; i++) {
            const char* H = "0123456789ABCDEF";
            char h[3] = { H[(sec[i] >> 4) & 0xF], H[sec[i] & 0xF], 0 };
            dbg64_str(h);
        }
        dbg64_str(ok ? " ok" : " BAD");
        dbg64_nl();
        if (ok) {
            if (out_drive) *out_drive = d;
            return true;
        }
    }
    dbg64_str("[CD] 没有可用的 ATAPI 光盘（下面是原始状态诊断）");
    dbg64_nl();
    for (int d = 0; d < 4; d++) ata64_atapi_diag(d);
    return false;
}

// ---- 诊断：把 ATAPI 选盘/识别每一步的原始状态打出来 ----
// 用途：自检失败时区分"设备压根不在这个驱动器号" / "0xA1 被拒绝" / "签名不对"。
void ata64_atapi_diag(int drive) {
    const uint16_t io = base_port(drive);
    const uint8_t st0 = inb((uint16_t)(io + 7));           // 选盘前
    outb((uint16_t)(io + 6), atapi_drive_select(drive));   // 选盘
    ata_delay(drive);
    const uint8_t st1 = inb((uint16_t)(io + 7));           // 选盘后
    outb((uint16_t)(io + 2), 0);
    outb((uint16_t)(io + 3), 0);
    outb((uint16_t)(io + 4), 0);
    outb((uint16_t)(io + 5), 0);
    outb((uint16_t)(io + 7), 0xA1);                        // IDENTIFY PACKET DEVICE
    const uint8_t st2 = inb((uint16_t)(io + 7));           // 命令发出后
    uint32_t spins = 0;
    while ((inb((uint16_t)(io + 7)) & 0x80) && spins < 2000000) spins++;
    const uint8_t st3 = inb((uint16_t)(io + 7));
    const uint8_t err = inb((uint16_t)(io + 1));
    const uint8_t mid = inb((uint16_t)(io + 4));
    const uint8_t hi  = inb((uint16_t)(io + 5));
    // 把可能的数据读掉，避免污染后续命令
    if (st3 & 0x08) for (int i = 0; i < 256; i++) (void)inw(io);
    dbg64_str("[CD] diag d="); dbg64_dec(drive);
    dbg64_str(" sel=0x");  dbg64_hex64(atapi_drive_select(drive));
    dbg64_str(" st0=0x");  dbg64_hex64(st0);
    dbg64_str(" st1=0x");  dbg64_hex64(st1);
    dbg64_str(" st2=0x");  dbg64_hex64(st2);
    dbg64_str(" st3=0x");  dbg64_hex64(st3);
    dbg64_str(" err=0x");  dbg64_hex64(err);
    dbg64_str(" mid=0x");  dbg64_hex64(mid);
    dbg64_str(" hi=0x");   dbg64_hex64(hi);
    dbg64_str(" spins=");  dbg64_dec(spins);
    dbg64_nl();
}

// ==================== 初始化（PATA IRQ14 + AHCI + NVMe）+ 自检 ====================
// 为什么放驱动里做：安装程序用 ATA，系统内核的 VFS/store 也用 ATA；两份内核的启动
// 路径各调用一次 ata64_init64()（kernel64.cpp 的 os_boot_path / setup64.cpp 的 setup64_run）。
//
// 设备控制寄存器（0x3F6/0x376）bit1 = nIEN：0 = 允许设备拉中断线。引导层只读过它、
// 没写过，这里显式清 0，保证 IRQ14 一定会被拉起来。
//
// ★ item 5a / item 6：这里同时把 AHCI(SATA) 与 NVMe 拉起来（两个 init 都幂等；没有控制器
//   只打一行 not found 就返回，PATA 路径完全不受影响）。**顺序有讲究**：
//   两个控制器都先初始化 —— 上层的磁盘枚举（setup64 的 enumerate_disks / part64 的形状探测）
//   靠 ata64_drive_count64() = 4 + ahci64_count64() + nvme64_count64() 决定要枚举几个槽，
//   枚举必须看到最终结果，不能"先枚举完再发现还有 SATA/NVMe 盘"。
// ★ v0.14.2 项3（读盘 160 KB/s → DMA 可行性**实测**）：只读配置空间，不写、不启 DMA。
//   QEMU 默认 pc/i440fx + PIIX3：Bus-Master IDE 的寄存器面在 **BAR4（I/O 空间）**，
//   两个通道各 8 字节（+0 cmd/+2 status 只接受 8 位访问，+4 PRDT 物理地址）。
//   这里把 vendor/device/class/CMD/BAR4 打出来，用来判「本机到底有没有 BMDMA 寄存器面」：
//     bar4 低 bit0=1 且 base!=0  ⇒ 寄存器面存在（能力齐）；
//     cmd bit2（BME）=0          ⇒ 真要用还得先把它置 1（本仓有 pci64_cfg_wr32，写法见 ahci64）。
//   ★ 本函数**不实现** DMA：PRD 表 / BM 命令序列 / 完成等待 / 自校验回退都没写，
//     本批登记为「未优化，DMA 属下一批」——别把这一行当成"已提速"。
static void ata64_bmdma_probe64(void) {
    const uint32_t bdf = (0u << 8) | (1u << 3) | 1u;      // 00:01.1 = PIIX3 IDE（bdf=(bus<<8)|(dev<<3)|fn）
    const uint32_t id  = pci64_cfg_rd32(bdf, 0x00);
    const uint32_t cls = pci64_cfg_rd32(bdf, 0x08);
    const uint32_t cmd = pci64_cfg_rd32(bdf, 0x04);
    const uint32_t bar = pci64_cfg_rd32(bdf, 0x20);
    const uint32_t base = bar & 0xFFFFFFFCu;
    dbg64_str("[ATA64] bmdma probe bdf=0x09 vendor=0x");
    dbg64_hex64(id & 0xFFFFu);
    dbg64_str(" device=0x");
    dbg64_hex64((id >> 16) & 0xFFFFu);
    dbg64_str(" class=0x");
    dbg64_hex64((cls >> 24) & 0xFFu);
    dbg64_str(" sub=0x");
    dbg64_hex64((cls >> 16) & 0xFFu);
    dbg64_str(" cmd=0x");
    dbg64_hex64(cmd & 0xFFFFu);
    dbg64_str(" bar4=0x");
    dbg64_hex64(bar);
    dbg64_str(" is_io=");
    dbg64_dec(bar & 1u);
    dbg64_str(" base=0x");
    dbg64_hex64(base);
    dbg64_str(" bme=");
    dbg64_dec((cmd >> 2) & 1u);
    dbg64_str(" => ");
    dbg64_str(((bar & 1u) && base) ? "BMDMA regs present (DMA not implemented)" :
                                      "no BMDMA regs");
    dbg64_nl();
}

// 探针的调用点在下面 ata64_init64() 里（只读，不写配置空间、不启 DMA）。

void ata64_init64() {
    ahci64_init64();                                    // 幂等：没有控制器 -> not found（优雅降级）
    (void)ahci64_selftest64();                          // 只读：每块 AHCI 盘读 LBA0（没盘/没控制器 -> skipped）
    nvme64_init64();                                    // 幂等：没有控制器 -> [NVME64] not found
    (void)nvme64_selftest64();                          // 只读：第一个命名空间读 LBA0（没盘/没控制器 -> skipped）
    if (g_ata64_irq_enabled) return;                    // 幂等
    outb(ctrl_port(0), 0x00);                           // 主通道：nIEN=0
    outb(ctrl_port(2), 0x00);                           // 从通道同样放开（IRQ15 未挂入口，仅取一致）
    pic_unmask64(14);
    g_ata64_irq_enabled = 1;
    dbg64_str("[ATA64] irq14 enabled (irq-driven waits, polling fallback)");
    dbg64_nl();
    (void)ata64_irq_selftest64();                       // 只读主通道 LBA0，验证中断确实到达
    ata64_bmdma_probe64();                              // 项3：只读，判 BMDMA 寄存器面在不在
    // ★ v0.10.1：负向对照 —— 驱动器号 4..7 是保留空洞（没有任何设备）。flush 必须**如实报失败**，
    //   这一行同时证明 ata64_flush64 的 "ok" 不是无条件打印的（正向在安装收尾 / 关机路径）。
    (void)ata64_flush64(4);                       // 只读：读 LBA0，验证中断确实到达
}

// 自检：主通道第一个 ATA 硬盘读 LBA 0（**只读，不写盘**）。
// PASS 条件 = 数据读回成功 且 irqs>0（IRQ14 确实到达）；拿不到主通道硬盘 -> skipped。
// FAIL mask：bit0=读失败、bit1=中断没到达（走了轮询回退）。
bool ata64_irq_selftest64() {
    int drive = -1;
    DiskInfo di;
    for (int d = 0; d < 2; d++) {                       // 只查主通道：IRQ14 覆盖 drive 0/1
        if (ata64_identify(d, &di) && di.present && !di.atapi) { drive = d; break; }
    }
    if (drive < 0) {
        dbg64_str("[ATA64] irq14 selftest skipped (no drive)");
        dbg64_nl();
        return false;
    }

    const uint32_t reads0  = ata64_irq14_reads;
    const uint32_t irqs0   = ata64_irq14_irqs;
    const uint32_t polled0 = ata64_irq14_polled;

    static uint8_t sec[512];
    const bool ok = ata64_read_sector(drive, 0, sec);   // 只读 LBA0

    const uint32_t reads  = ata64_irq14_reads  - reads0;
    const uint32_t irqs   = ata64_irq14_irqs   - irqs0;
    const uint32_t polled = ata64_irq14_polled - polled0;

    dbg64_str("[ATA64] irq14 selftest reads=");
    dbg64_dec(reads);
    dbg64_str(" irqs=");
    dbg64_dec(irqs);
    dbg64_str(" polled=");
    dbg64_dec(polled);
    const int mask = (ok ? 0 : 1) | (irqs > 0 ? 0 : 2);
    dbg64_str(mask == 0 ? " status=ok" : " status=fail");
    dbg64_nl();

    if (mask == 0) {
        dbg64_str("[ATA64] irq14 selftest PASS");
        dbg64_nl();
        return true;
    }
    dbg64_str("[ATA64] irq14 selftest FAIL mask=");
    dbg64_dec((uint64_t)mask);
    dbg64_nl();
    return false;
}

// ==================== ★ v0.9.26：光驱（CD-ROM）枚举 / 读 / 容量 ====================
// 设计与边界（先读，避免误期待）：
//   * 本段一切 LBA/sector 计数都是 **2048B 光盘块**（见 ata64.h 的说明），
//     与上面的 ata64_read（512B 硬盘扇区）严格分开，绝不共用一个 count 语义。
//   * 枚举覆盖两条通路：PATA 侧 ATAPI（驱动器号 0..3，QEMU `-cdrom` 默认就挂这里）
//     与 AHCI 侧 ATAPI（驱动器号 = ATA64_CD_AHCI_BASE + idx，q35/真机 SATA 光驱）。
//   * 探测**只读端口**：PATA 侧先看 LBA mid/high 的 0x14/0xEB 签名，命中才发 0xA1。
//     为什么不做成"对 0..3 全发 IDENTIFY"：绝大多数验收夹具没有光驱，那样每次启动都
//     要多花 4 条完整 IDENTIFY 命令的时间，还会改设备状态（0xEC 对光驱是非法命令）。
static int  g_cd_n = -1;                          // -1 = 还没探测过
static int  g_cd_drv[ATA64_CD_MAX];
static char g_cd_mdl[ATA64_CD_MAX][41];
static uint32_t g_cd_blocks[ATA64_CD_MAX];        // READ CAPACITY 缓存（0 = 没查到，如实）

// PATA 侧"这里是不是 ATAPI"的判断。
// ★ 实测教训（v0.9.26 第一次上机）：最初写的是"只读端口看 LBA mid/high = 0x14/0xEB"的
//   廉价签名探测 —— 在 QEMU 的 IDE 光驱上**读不到签名**（扫描结果 0 台，日志里连
//   [CD64] cdrom 行都不出现）。原因不需要猜：ata64_identify() 本来就是"发 0xEC -> 看
//   0x14/0xEB 签名 -> 转 0xA1 拿型号并清干净设备状态"这一条已经过安装程序验证的路径，
//   而裸读端口少了选盘后的状态同步。所以这里**直接复用 ata64_identify**。
static bool cd_probe_pata64(int drive, char* model_out, int cap, DiskInfo* out_di) {
    DiskInfo di;
    if (!ata64_identify(drive, &di)) return false;
    if (!di.present || !di.atapi) return false;
    for (int i = 0; i < cap && i < 41; i++) model_out[i] = di.model[i];
    if (out_di) *out_di = di;
    return true;
}

static void cd_scan64(void) {
    if (g_cd_n >= 0) return;
    g_cd_n = 0;
    // ① PATA 侧 ATAPI
    for (int d = 0; d < 4 && g_cd_n < (int)ATA64_CD_MAX; d++) {
        char mdl[41];
        if (!cd_probe_pata64(d, mdl, 41, nullptr)) continue;
        g_cd_drv[g_cd_n] = d;
        for (int i = 0; i < 41; i++) g_cd_mdl[g_cd_n][i] = mdl[i];
        g_cd_blocks[g_cd_n] = 0;
        g_cd_n++;
    }
    // ② AHCI 侧 ATAPI（SATA 光驱）
    const int n = ahci64_cd_count64();
    for (int i = 0; i < n && g_cd_n < (int)ATA64_CD_MAX; i++) {
        DiskInfo di;
        if (!ahci64_cd_info64(i, &di) || !di.present || !di.atapi) continue;
        g_cd_drv[g_cd_n] = ATA64_CD_AHCI_BASE + i;
        for (int k = 0; k < 41; k++) g_cd_mdl[g_cd_n][k] = di.model[k];
        g_cd_blocks[g_cd_n] = 0;
        g_cd_n++;
    }
    // 汇总行：**无论找到几台都打**（验收要能区分"这台机器没有光驱"与"探测失败"；
    // 前面那次 v0.9.26 首轮上机就是因为扫描静默返回 0 台，日志里没有任何 [CD64] 行）
    dbg64_line_begin64();
    dbg64_str("[CD64] scan cds=");
    dbg64_dec((uint64_t)g_cd_n);
    dbg64_str(" pata_probed=4 ahci_atapi=");
    dbg64_dec((uint64_t)n);
    dbg64_nl();
    dbg64_line_end64();
    // 每台光驱一行（验收按行 grep）
    for (int i = 0; i < g_cd_n; i++) {
        dbg64_line_begin64();
        dbg64_str("[CD64] cdrom idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" drive=");
        dbg64_dec((uint64_t)g_cd_drv[i]);
        dbg64_str(" bus=");
        dbg64_str((g_cd_drv[i] >= ATA64_CD_AHCI_BASE) ? "ahci" : "pata");
        dbg64_str(" model=");
        dbg64_str(g_cd_mdl[i]);
        dbg64_str(" atapi=1");
        dbg64_nl();
        dbg64_line_end64();
    }
}

int ata64_cd_count64() {
    cd_scan64();
    return (g_cd_n < 0) ? 0 : g_cd_n;
}
int ata64_cd_drive64(int idx) {
    cd_scan64();
    if (idx < 0 || idx >= g_cd_n) return -1;
    return g_cd_drv[idx];
}
const char* ata64_cd_model64(int idx) {
    cd_scan64();
    if (idx < 0 || idx >= g_cd_n) return "";
    return g_cd_mdl[idx];
}

bool ata64_cd_read64(int drive, uint32_t lba, uint32_t sectors, void* buf) {
    if (drive >= ATA64_CD_AHCI_BASE)
        return ahci64_cd_read64(drive - ATA64_CD_AHCI_BASE, lba, sectors, buf);
    if (drive < 0 || drive > 3) return false;                  // 4..7 空洞 / 越界：如实失败
    return ata64_atapi_read(drive, lba, sectors, buf);
}

bool ata64_cd_capacity64(int drive, uint32_t* out_sectors, uint32_t* out_bytes) {
    if (out_sectors) *out_sectors = 0;
    if (out_bytes) *out_bytes = 0;
    if (drive >= ATA64_CD_AHCI_BASE)
        return ahci64_cd_capacity64(drive - ATA64_CD_AHCI_BASE, out_sectors, out_bytes);
    if (drive < 0 || drive > 3) return false;
    // 缓存命中就直接给（READ CAPACITY 每次都要发一条 PACKET，没必要反复问）
    for (int i = 0; i < g_cd_n; i++) {
        if (g_cd_drv[i] != drive) continue;
        if (g_cd_blocks[i] != 0) {
            if (out_sectors) *out_sectors = g_cd_blocks[i];
            if (out_bytes) *out_bytes = 2048u;
            return true;
        }
        break;
    }
    const uint16_t io = base_port(drive);
    outb((uint16_t)(io + 6), atapi_drive_select(drive));
    ata_delay(drive);
    if (!ata_wait_ready(drive)) return false;
    uint8_t cdb[12];
    for (int i = 0; i < 12; i++) cdb[i] = 0;
    cdb[0] = 0x25;                                             // READ CAPACITY(10)
    uint8_t rb[8];
    if (!atapi_packet(drive, cdb, rb, 8)) return false;
    const uint32_t last = ((uint32_t)rb[0] << 24) | ((uint32_t)rb[1] << 16) |
                          ((uint32_t)rb[2] << 8) | (uint32_t)rb[3];
    const uint32_t blk  = ((uint32_t)rb[4] << 24) | ((uint32_t)rb[5] << 16) |
                          ((uint32_t)rb[6] << 8) | (uint32_t)rb[7];
    const uint32_t blocks = last + 1u;
    for (int i = 0; i < g_cd_n; i++) if (g_cd_drv[i] == drive) g_cd_blocks[i] = blocks;
    if (out_sectors) *out_sectors = blocks;
    if (out_bytes) *out_bytes = blk ? blk : 2048u;
    return true;
}
