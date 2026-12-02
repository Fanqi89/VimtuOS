// kernel64.cpp - Vimtu64 纯 64 位（长模式）内核入口与 M0 自检
//
// 与 kernel/kernel.cpp 的关系：
//   kernel.cpp 是 32 位内核的入口（32 位构建专用，内含 32 位内联汇编与 32 位中断帧假设）。
//   本文件是 **64 位构建专用入口**，从零开始验证长模式引导链，不引用任何 32 位专用代码。
//   两者分别由 build.sh（32 位）与 build64.sh（64 位）编译，互不影响：
//   32 位构建不会看到这个文件，64 位构建也不编译 kernel.cpp。
//
// 阶段目标（M0）：证明"BIOS -> loader -> 长模式 -> 64 位 C++ 代码"这段链路成立，
//   并且能正确读到 loader 写的 BootInfo（VBE 模式、LFB 地址、E820 表）。
//   本阶段不建立 IDT、不开中断、不跑 GUI —— 那些是 M1 的工作，必须建立在 M0 全绿之上。
//
// 自动断言（由 tests/boot64_assert.py 读串口日志判定）：
//   [LM64] ENTERED LONG MODE   长模式成立
//   [LM64] BOOTINFO OK
//   [LM64] LFB ...             图形模式参数可读
#include "fb.h"
// ★ 驱动线 3：virtio-gpu 2D 驱动（显示后端；两份内核都链 —— 安装程序的向导画面也走同一条上屏路径）
#include "virtio_gpu64.h"
#include "gpu64.h"          // ★ v0.9.4：通用 GPU 层（P1）—— 枚举/厂商识别/BAR/命令寄存器/只读探测
#include "drm64.h"
#include "vmware64.h"        // ★ v0.9.19：VMware SVGA 阶段 1（FIFO/ENABLE/UPDATE）          // ★ v0.9.12：DRM/KMS + evdev 门面（只进系统内核；安装介质核心里是 weak 兜底）
#include "font.h"
#include "input.h"
// ---- 硬件清单 / ACPI 平台表 / VimtuFS2 文件系统：两份内核都链接（只读探测 + 内存假盘自检）----
#include "hwinfo64.h"   // CPUID + PCI 只读枚举
#include "acpi64.h"     // RSDP -> RSDT/XSDT -> FADT/MADT 只读解析
#include "edid64.h"
#include "sysfs64.h"       // ★ v0.9.24：/sys 合成节点树（只读）     // 显示器 EDID（引导层已落在 0x7600）只读解析：厂商/名字/首选时序/刷新率
#include "vfs64.h"      // 真文件系统 VimtuFS2（v3 目录树；安装程序格式化分区要用）
#include "drive64.h"    // 盘符/驱动器枚举层（C: = 系统卷；只读扫描，见 os_boot_path）
#include "fs64.h"       // ★ 批次 K：统一文件系统分派层（VimtuFS2 读写 / FAT32 只读）
#include "iso9660_64.h" // ★ v0.9.26：光盘 ISO9660 只读卷（PVD/目录记录/文件读）
#include "ata64.h"      // ATA：IRQ14 中断驱动等待（超时回退 PIO 轮询），系统内核也要初始化
#ifndef VIMTU_INSTALLER_MEDIA
#include "store64.h"    // 设置持久化 store：只有系统内核链接它（安装程序不链 store64.cpp）
#endif
#ifdef VIMTU_INSTALLER_MEDIA
#include "setup64.h"          // 只有安装介质的内核需要安装界面
#endif

#ifndef VIMTU_INSTALLER_MEDIA
#include "gui64.h"      // 64 位桌面外壳（只有"系统内核"链接它；安装程序内核走向导）
#endif
#include "task64.h"     // 调度器（同样只进系统内核：安装程序内核不链它）
#ifndef VIMTU_INSTALLER_MEDIA
#include "usermode64.h" // 用户态（ring3）：建用户页 + 进/出 ring3（只在系统内核路径里调用）
#include "display64.h"  // 运行期显示层：模式清单 + 0x3DA 实测刷新率 + EDID 对比（只进系统内核）
#include "fd64.h"       // 小 FD 层（终端文件命令 + ring3 open/read/close 的公共底座）
#include "flock64.h"    // ★ v0.12.20：文件锁（flock/fcntl 记录锁）的自检
#include "futex64.h"   // ★ 本批：真 futex 等待队列（WAIT/WAKE）的记账自检
#include "mt64.h"      // ★ 本批：clone 线程 / 线程退出门控的任务侧自检
#include "syscall64.h"  // int 0x80 系统调用分发（两份内核都链接实现，安装程序不调用）
#include "app64.h"      // VAP64 可安装应用：安装器 + 启动器（只进系统内核，见 os_boot_path）
#include "elf64.h"      // ELF64 加载器（自有静态 ELF64 程序 + syscall 指令路径；只进系统内核）
#include "net64.h"      // 网络：e1000 驱动 + ARP/ICMP（只进系统内核；启动链里跑一次探测）
#include "proc64.h"      // 进程/地址空间（批次 C：每进程 CR3 + fork/execve/wait4；只进系统内核）
// ★ A5：Wayland 基础骨架（surface/buffer/commit/seat + 最小合成器；只进系统内核，见 wl64.h）
#include "wl64.h"
#include "usb64.h"      // USB 主机：UHCI + HID 引导键盘（只进系统内核；按键注入 PS/2 同一队列）
#include "xhci64.h"     // ★ xHCI（USB 3.x）+ HID 键盘 + USB 存储（只进系统内核，同 usb64）
#include "ehci64.h"     // ★ EHCI（USB 2.0）+ USB 存储（可写）；只进系统内核，同 usb64/xhci64
#include "apic64.h"    // LAPIC + IOAPIC 接管中断路由（只进系统内核；拿不到就留在 PIC）
#include "smp64.h"     // SMP：启动 AP（INIT-SIPI-SIPI + 低端跳板；只进系统内核）
// ---- 本轮移植的四个子系统（都只进系统内核，见 build64.sh 的 SRCS_OS）----
#include "config64.h"    // 系统配置：类型化 KV，落在 store64 上（真落盘）
#include "session64.h"   // 会话/应用内容策略（关窗清状态、退出保存、启动恢复）
#include "sysstate64.h"  // 运行状态机 + 模块注册表 + 健康报告 + ring log
#include "panic64.h"     // 蓝屏（BSOD）+ 看门狗（gui64 帧心跳）
// ---- ★ 本批（P1c）：多用户骨架（用户表/口令哈希/会话身份）----
//   必须在 vfs64 挂载系统卷 + config64_init64 之后 init（见 os_boot_path 的调用点）。
#include "userdb64.h"
// ---- 批次 A 后半的两个子系统（同样只进系统内核；os_boot_path 里注册 + 跑）----
#include "preload64.h"   // 字形/图标预热（进桌面之前跑一轮，带 rdtsc64 实测证据）
#include "sig64.h"          // ★ A4-5：信号投递（selftest / tty-int 自检 / 进程信号状态查询）
#include "fontcfg64.h"      // v0.4.8：最小 fontconfig（/etc/fonts.conf -> 笔画加厚 / UI AA）
uint32_t sig64_suppressed64();          // 打点预算节流统计（收尾打一行）
// ---- Intel HDA 声卡（kernel/hda64.cpp；只进系统内核，与 net64/usb64 同一批）----
//   class 0x0403 + BAR0 MMIO + CORB/RIRB + AFG->DAC->Pin + SD0 播放流；全程轮询。
//   没声卡只打一行 [HDA64] not found，系统照常启动（面板/设置页按 ready 如实降级）。
#include "hda64.h"
#include "update64.h"    // update 子系统（标记 -> 应用 -> store/重启；不是真"升级包"，见其头文件）
// ---- 文件资源管理器 / 此电脑（只进系统内核；外壳 gui64 的 app_mypc_open64 转调它）----
#include "explorer64.h"  // "此电脑"+盘内浏览：纯逻辑自检在启动期跑一次（[EXPL] selftest PASS）
#include "trash64.h"     // ★ v0.11.6：回收站自检（[TRASH64] selftest PASS）—— 启动期跑一次 put/restore/purge 往返
#include "deskdir64.h"    // ★ v0.11.7：桌面 = 真实文件夹——启动期跑一次纯逻辑自检（[DESKDIR] selftest PASS）
#include "iso64.h"        // ★ v0.11.8：ring3 真隔离（CR0.WP / CR4.SMEP / 地址空间审计）
#include "rand64.h"       // ★ v0.12.3：密码学级随机数（TLS 的前置）
// ★ 本批（演示程序搬进系统卷）：user_demo64.bin / user_fbdemo64.bin / user_hello.bin /
//   user_libctest.bin / user_fbdemo.bin / evshm.elf / sig64.elf 这些**内嵌 blob 的字节已全部
//   搬走**（构建期有"内核二进制里搜不到 64B 探针"断言）：
//     * 交付：系统卷里的文件（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；
//       /evshm.elf 与 /sig64.elf 由 proc64/sig64 的启动期路径装进系统卷（见各自文件）；
//     * 兜底：tools/demo_pack_win.py 生成的"原始区"（build64/demo64_raw.bin，构建期 dd 进
//       system.img 的 LBA 7497 起）——只兜"卷里没有且是空夹具"这一情形，内核二进制里
//       只有路径/偏移/长度表（kernel/demo64.h），字节数为 0。见 kernel/demo64.cpp 的说明。
// ★ A2：跑哪个 fbdemo —— 0（默认）= C 版（user/apps/fbdemo.c）；1 = A1 的汇编版（user/fbdemo.asm）。
//   由 build64.sh 按环境变量 VIMTU_USER_FBDEMO 定义（默认 c；=asm 时切回汇编版，二进制行为一致）。
#ifndef VIMTU_USER_FBDEMO_ASM
#define VIMTU_USER_FBDEMO_ASM 0
#endif
#endif

#include <stdint.h>
#include <stddef.h>

#include "../bootinfo.h"
#include "debug64.h"
#include "memlayout64.h"
// ★ 本批：演示程序 blob 的"原始区"偏移表（只有元数据；正常交付 = 系统卷里的文件）
#include "demo64.h"

#include "console64.h"   // ★ 批次 N：开机滚屏引导控制台（启动日志环形缓冲 + 回放 + dmesg）
#include "rust64.h"      // ★ 项目路线（C + C++ + Rust）：Rust 模块 gui_rs 的 C 链接声明
                         //   （设计 Token + 主题配色；只有**系统内核**链接它，见 build64.sh）
#ifndef VIMTU_INSTALLER_MEDIA
#include "r3drv64.h"
#include "ext4vol64.h"   // ★ v0.9.40：内核 -> 服务 的反向 RPC（ext4 只读挂载底座）     // ★ v0.9.33：ring3 驱动框架（安装介质内核不带 proc64，整段不编）
#endif
#include "hwui64.h"      // ★ item 5a：屏幕硬件检查报告（**两份内核都编**：安装介质与系统内核共用）
// ---- 平台层（64 位）：PIC/PIT/IDT/TSS/RTC，实现在 kernel/x86_64.cpp ----
#include "x86_64.h"
// ---- 图形栈与输入（与 32 位共用同一份源文件：只依赖 port.h / fb.h 等纯 IO 接口）----
#include "fb.h"
#include "font.h"
#include "input.h"
// linker64.ld 提供
// ---- 64 位内存管理：物理页池 + 内核堆 + 编译器辅助例程（kernel/mem64.cpp）----
#include "mem_64.h"
extern "C" char __bss_start[];
extern "C" char __bss_end[];

static void bss_clear_64() {
    volatile uint64_t* p = (volatile uint64_t*)__bss_start;
    volatile uint64_t* e = (volatile uint64_t*)__bss_end;
    // ★ 进度打点：搬高半区之后，VMware EFI 下曾在"清 BSS"阶段复位（OVMF 正常）。
    //   BSS 有 36MB（含 fb 的 33MB 后备缓冲），每 8MB 打一个点，
    //   这样能区分"清到哪一片出问题"和"一开始就崩"。
    while (p < e) {
        *p++ = 0;
        if (((uint64_t)(uintptr_t)p & 0x7FFFFFULL) == 0) dbg64_putc('.');
    }
    dbg64_str(" |");
}

// 停机（IDT 尚未建立，只能 hlt + 空转）
[[noreturn]] static void halt_forever(const char* reason) {
    dbg64_str("[LM64] HALT: ");
    dbg64_str(reason);
    dbg64_nl();
    for (;;) { __asm__ volatile("cli; hlt"); }
}

static void dump_e820(const BootInfo* bi) {
    if (bi->mem_entries == 0 || bi->mem_map_addr == 0) {
        dbg64_str("[LM64] E820 NONE");
        dbg64_nl();
        return;
    }
    const E820Entry* e = (const E820Entry*)(uintptr_t)bi->mem_map_addr;
    uint32_t n = bi->mem_entries;
    if (n > 64) n = 64;

    uint64_t usable = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t base = ((uint64_t)e[i].base_high << 32) | e[i].base_low;
        uint64_t len  = ((uint64_t)e[i].len_high  << 32) | e[i].len_low;
        if (e[i].type == 1) {
            // 只累计 1MB 以上的可用区（低端 640KB 保留给引导链/BIOS 数据）
            uint64_t top = base + len;
            uint64_t lo = base > 0x100000 ? base : 0x100000;
            if (top > lo) usable += (top - lo);
        }
        if (i < 8) {
            dbg64_str("[LM64] E820[");
            dbg64_dec(i);
            dbg64_str("] base=");
            dbg64_hex64(base);
            dbg64_str(" len=");
            dbg64_hex64(len);
            dbg64_str(" type=");
            dbg64_dec(e[i].type);
            dbg64_str(" size_kb=");
            dbg64_dec(len / 1024);
            dbg64_nl();
        }
    }
    dbg64_str("[LM64] E820 usable_above_1M_kb=");
    dbg64_dec(usable / 1024);
    dbg64_nl();
}

static uint64_t read_rsp64() { uint64_t v; __asm__ volatile("mov %%rsp, %0" : "=r"(v)); return v; }
static uint64_t read_cs64()  { uint64_t v; __asm__ volatile("mov %%cs, %0"  : "=r"(v)); return v & 0xFFFF; }

// ==================== 已安装系统的启动路径 ====================
// 走到这里说明运行的不是安装介质，而是装到硬盘上的系统。64 位的桌面栈已经就位：
// 外壳在 kernel/gui64.cpp，应用在 calc64/mines64/terminal64/settings64/taskmgr64.cpp。
//   注意：串口那两行 "[OS] booted from installed disk" 与 "[OS] ready (idle)" 是自动验收
//   （tests/install_flow_test.py、tests/vmware_install_test.py）依赖的断言，勿删。
//   安装程序内核不带桌面（gui64.cpp 不进它的链接），所以整段用 #ifndef 包起来。
// ==================== 批次 B：ring3 槽位复用回归（缺陷根治的现场证明）====================
// 缺陷：usermode64.cpp 的 in_ring3 是**按任务槽位**的位图；ring3 进程被 kill（SIGKILL/SIGTERM）
//   时不会从 user64_enter64 正常返回，那一槽的位永远留着 —— 复用该槽的新任务进 ring3 会失败
//   （[USER64] enter FAILED reason=2）。本批次在 task64 的 kill/reap/exit/force-remove 路径清位。
// 这个自检就是回归证明：连续 rounds 轮"建 ring3 进程 -> 确认真进 ring3 -> kill(9) -> 收尸 ->
//   等任务槽回收 -> 下一轮必须复用**同一个槽**并再次成功进 ring3"。
// 为什么用 /spin.elf：它永不退出（nanosleep 死循环），所以 kill 时**必然**处在 ring3 里 ——
//   这正是会留下脏位的那个场景（普通会自己退出的程序走的是"正常返回 -> 自己清位"那条路）。
// 打点（自动验收 grep）：
//   [USER64] slotreuse round=<n> slot=<s> pid=<p> enter=ok
//   [USER64] slotreuse PASS rounds=<n> slot=<s>      /  FAIL round=<n> reason=<k>
#ifndef VIMTU_INSTALLER_MEDIA
// ★ 本批：/spin.elf 与 /musl_hello.elf 的字节已搬走（系统卷交付 + 原始区兜底）：
//   这里不再有 objcopy 出来的符号，只有 kernel/demo64.h 的路径查找。见本文件顶部的说明。

// 任务表快照查询（-1 = 该任务已不在表里 = 槽已回收）
static int k64_task_state_of64(uint32_t id) {
    for (int i = 0; i < TASK64_MAX; i++) {
        Task64Info in;
        if (task_info64(i, &in) == 0) continue;
        if (in.id == id) return (int)in.state;
    }
    return -1;
}
static int k64_proc_state_of64(int pid) {
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64Info in;
        if (proc64_info64(i, &in) == 0) continue;
        if ((int)in.pid == pid) return (int)in.state;
    }
    return -1;
}
static uint32_t k64_proc_task_id64(int pid) {
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64Info in;
        if (proc64_info64(i, &in) == 0) continue;
        if ((int)in.pid == pid) return in.task_id;
    }
    return 0;
}

static void ring3_slot_reuse_demo64(const char* path, int rounds) {
    // 幂等安装 /spin.elf（与终端 `proc run spin` 用的是同一份交付）：卷里已有直接用；
    // 没有（空夹具盘）就从构建期的"原始区"取字节装进去 —— 内核二进制里没有它的字节。
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat(path, &ty, &sz) != 0) {
        uint32_t len = 0;
        const uint8_t* blob = demo64_blob_find64(path, &len);
        if (!blob || len == 0 || vfs64_write(path, blob, (int)len) < 0) {
            dbg64_line_begin64();
            dbg64_str("[USER64] slotreuse skipped (cannot install /spin.elf)\n");
            dbg64_line_end64();
            return;
        }
    }

    int slot_expect = -1;
    int same_slot   = 1;
    for (int r = 1; r <= rounds; r++) {
        int reason = 0;
        const int pid = proc64_create64("slotchk", 0);
        if (pid < 0) { reason = 1; }                              // 建进程失败
        if (reason == 0 && proc64_start_elf64(pid, path) != 0) {  // 装载/建任务失败
            proc64_destroy64(pid);
            reason = 2;
        }
        uint32_t tid = 0;
        int slot = -1;
        if (reason == 0) {
            tid  = k64_proc_task_id64(pid);
            slot = task_slot_of_id64(tid);
            if (slot < 0) reason = 3;                             // 拿不到槽位
        }
        if (reason == 0) {
            // 有界等待"真的进了 ring3"：任务被调度过（RUNNING/SLEEP）且进程没有秒退。
            // 失败模式（reason=2 进不去 ring3）会让进程立刻 EXITED、任务变 DEAD —— 这里必现。
            task64_set_quiet64(tid, 1);                           // 回归自检的任务安静（原因见 task64.h）
            int reached = 0;
            for (int k = 0; k < 120; k++) {                       // 120 × 5ms = 600ms 上限
                task_sleep64(5);
                if (k64_proc_state_of64(pid) == (int)PROC64_EXITED) break;
                const int ts = k64_task_state_of64(tid);
                if (ts < 0 || ts == TASK64_DEAD) break;
                if (ts == TASK64_RUNNING || ts == TASK64_SLEEP) { reached = 1; break; }
            }
            if (!reached) {
                reason = 4;                                       // 没被调度起来（或已死）
            } else {
                // 再确认一次"稳定活着"（排除刚好采样在失败入口的微秒窗口里）
                task_sleep64(20);
                const int ts2 = k64_task_state_of64(tid);
                const int ps2 = k64_proc_state_of64(pid);
                if (ts2 < 0 || ts2 == TASK64_DEAD || ps2 == (int)PROC64_EXITED) reason = 5;
            }
        }

        if (reason != 0) {
            if (pid > 0) { (void)proc64_kill64(pid, 9); if (proc64_find64(pid)) proc64_destroy64(pid); }
            dbg64_line_begin64();
            dbg64_str("[USER64] slotreuse FAIL round=");
            dbg64_dec((uint64_t)r);
            dbg64_str(" reason=");
            dbg64_dec((uint64_t)reason);
            dbg64_nl();
            dbg64_line_end64();
            return;
        }

        if (slot_expect < 0) slot_expect = slot;
        else if (slot != slot_expect) same_slot = 0;
        dbg64_line_begin64();
        dbg64_str("[USER64] slotreuse round=");
        dbg64_dec((uint64_t)r);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(" pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" enter=ok\n");
        dbg64_line_end64();

        // 真 kill（SIGKILL=9）：进程变 EXITED、任务变 DEAD 并挂进回收队列。
        // 目标进程此刻在 ring3（spin 的 nanosleep 循环里）—— 正是会留下脏位的场景。
        (void)proc64_kill64(pid, 9);
        if (proc64_find64(pid)) proc64_destroy64(pid);
        // 有界等待任务槽真回收（下一轮才会复用它）；task_sleep64 内部会 task_yield64 -> task_drain_reap。
        for (int k = 0; k < 100; k++) {                            // 100 × 5ms = 500ms 上限
            task_sleep64(5);
            if (k64_task_state_of64(tid) < 0) break;               // 槽已 FREE（任务表里查不到）
        }
    }

    dbg64_line_begin64();
    if (same_slot) {
        dbg64_str("[USER64] slotreuse PASS rounds=");
        dbg64_dec((uint64_t)rounds);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)(slot_expect < 0 ? 0 : slot_expect));
        dbg64_str("\n");
    } else {
        dbg64_str("[USER64] slotreuse FAIL reason=6 (slot not reused)\n");
    }
    dbg64_line_end64();
}

// ==================== ★ A3：musl 静态程序（真进程 + ring3）====================
// 怎么做（与 /hello.elf 那条"内嵌 blob -> 装进 VimtuFS2 -> 从盘上读出来跑"完全同一套路，
// 但**跑法**升级成"真进程"）：
//   1) 把 musl 静态 ELF 幂等装成 VimtuFS2 的 /musl_hello.elf —— 字节来自系统卷/原始区
//      （构建期不再内嵌进内核：正常路径 = 卷里已有；空夹具 = 原始区，见 kernel/demo64.h）；
//   2) 用 proc64_create64 + proc64_start_elf64 建**真进程**（自己的 CR3/任务），由
//      elf64_load_for_exec64 从**文件系统**读出来装载（打点 [ELF64] load … via=execve）；
//   3) 有界等待它退出（Proc64Info.state == PROC64_EXITED），收尸 + 打点。
// 为什么必须走进程而不是 user64_run_capp64 那条"平铺 blob"路：
//   musl 启动期要 arch_prctl(ARCH_SET_FS) 真写 IA32_FS_BASE（%fs 上的 TLS：errno 就在里面），
//   而 syscall64 的共享模式（没有进程上下文）只**记账**不写 MSR —— 走了也起不来（会 #PF）。
//   进程路径由 proc64_set_fs_base64 真写 MSR，且任务切换会保存/恢复（见 proc64.h 第 3 条）。
// 如实边界：UEFI（共享地址空间）下建不了进程 -> 只打一行跳过，绝不假装跑过。
// 打点（tests/musl64_test.py grep）：
//   [ELF64] install ok path=/musl_hello.elf bytes=<n>   / install skipped (exists) /musl_hello.elf size=<n>
//   [MUSL64] launch path=<p> pid=<n>                    （已建进程并挂上）
//   [MUSL64] done pid=<n> exited=<0|1> code=<n> ticks=<n>
//   [MUSL64] skipped (user window unavailable) / skipped (shared address space mode) / FAILED reason=<r>
static const char MUSL64_PATH64[] = "/musl_hello.elf";
static const char MUSL64_NAME64[] = "muslhello";

static int musl64_install64(const char* path) {
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat(path, &ty, &sz) == 0) {
        dbg64_line_begin64();
        dbg64_str("[ELF64] install skipped (exists) ");
        dbg64_str(path);
        dbg64_str(" size=");
        dbg64_dec(sz);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    uint32_t len = 0;
    const uint8_t* blob = demo64_blob_find64(path, &len);
    if (!blob || len == 0) {
        dbg64_line_begin64();
        dbg64_str("[MUSL64] FAILED reason=blob-empty\n");
        dbg64_line_end64();
        return -1;
    }
    if (vfs64_write(path, blob, (int)len) != (int)len) {
        dbg64_line_begin64();
        dbg64_str("[MUSL64] FAILED reason=install path=");
        dbg64_str(path);
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    dbg64_line_begin64();
    dbg64_str("[ELF64] install ok path=");
    dbg64_str(path);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)len);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

static void musl64_demo64(const char* path) {
    const char* p = (path && path[0] == '/') ? path : MUSL64_PATH64;
    if (!user64_available64()) {
        dbg64_line_begin64();
        dbg64_str("[MUSL64] skipped (user window unavailable on this boot path)\n");
        dbg64_line_end64();
        return;
    }
    if (musl64_install64(p) != 0) return;
    if (!proc64_isolate64()) {                          // UEFI/固件页表：共享地址空间模式
        dbg64_line_begin64();
        dbg64_str("[MUSL64] skipped (shared address space mode: arch_prctl would not write IA32_FS_BASE)\n");
        dbg64_line_end64();
        return;
    }

    const int pid = proc64_create64(MUSL64_NAME64, 0);
    if (pid <= 0) {
        dbg64_line_begin64();
        dbg64_str("[MUSL64] FAILED reason=create\n");
        dbg64_line_end64();
        return;
    }
    if (proc64_start_elf64(pid, p) != 0) {
        if (proc64_find64(pid)) proc64_destroy64(pid);
        dbg64_line_begin64();
        dbg64_str("[MUSL64] FAILED reason=start path=");
        dbg64_str(p);
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    dbg64_line_begin64();
    dbg64_str("[MUSL64] launch path=");
    dbg64_str(p);
    dbg64_str(" pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_nl();
    dbg64_line_end64();

    // 有界等待（10 秒上限）：musl 程序自己会 exit(7)；超时就 SIGKILL 并如实打点。
    const uint64_t t0 = g_ticks64;
    int exited = 0;
    while ((g_ticks64 - t0) < (uint64_t)PIT_HZ_64 * 10u) {
        if (k64_proc_state_of64(pid) == (int)PROC64_EXITED) { exited = 1; break; }
        if (k64_proc_state_of64(pid) < 0) break;         // 进程没了（理论上不该）
        task_sleep64(2);
    }
    int code = -1;
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64Info in;
        if (proc64_info64(i, &in) == 0) continue;
        if ((int)in.pid == pid) { code = in.exit_code; break; }
    }
    if (!exited) {
        (void)proc64_kill64(pid, 9);
        dbg64_line_begin64();
        dbg64_str("[MUSL64] TIMEOUT pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" -> SIGKILL\n");
        dbg64_line_end64();
    }
    if (proc64_find64(pid)) {
        Proc64Info in;
        for (int i = 0; i < PROC64_MAX; i++) {
            if (proc64_info64(i, &in) == 0) continue;
            if ((int)in.pid == pid) { code = in.exit_code; break; }
        }
        proc64_destroy64(pid);
    }
    dbg64_line_begin64();
    dbg64_str("[MUSL64] done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)(exited ? 1 : 0));
    dbg64_str(" code=");
    if (code < 0) dbg64_putc('-');
    dbg64_dec((uint64_t)(code < 0 ? -code : code));
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ A3 下半：动态链接（PT_INTERP）+ FPU/xmm 上下文回归 ====================
// 四份产物（构建期不再 objcopy 进内核；交付 = 系统卷里的文件，字节由 tools/demo_pack_win.py
// 写入 + 逐字节回读自检；空夹具盘则由启动期从"原始区"取字节装进卷 —— 见 kernel/demo64.h）：
//   ldvimtu.so   我们的动态链接器（装到 /lib/ldvimtu.so）
//   libfoo.so    演示共享库（装到 /lib/libfoo.so）
//   dynhello.elf 动态主程序（装到 /dynhello.elf；PT_INTERP = /lib/ldvimtu.so）
//   xmmsse.elf   FPU/xmm 回归程序（装到 /xmmsse.elf；两个进程同时跑）

static const char DYNLINK_MAIN64[]  = "/dynhello.elf";
static const char DYNLINK_LIBDIR64[] = "/lib";
static const char DYNLINK_INTERP64[] = "/lib/ldvimtu.so";
static const char DYNLINK_LIB64[]   = "/lib/libfoo.so";
static const char XMM64_PATH64[]    = "/xmmsse.elf";

// 幂等安装一份产物：卷里已存在就 skipped (exists)；没有就从"原始区"取字节装进去
// （内核二进制里一个字节都没有这些产物 —— 见 kernel/demo64.h）。
static int dynlink64_install_file64(const char* path, const char* what) {
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat(path, &ty, &sz) == 0) {
        dbg64_line_begin64();
        dbg64_str("[ELF64] install skipped (exists) ");
        dbg64_str(path);
        dbg64_str(" size=");
        dbg64_dec(sz);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    uint32_t len = 0;
    const uint8_t* blob = demo64_blob_find64(path, &len);
    if (!blob || len == 0) {
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] FAILED reason=blob-empty file=");
        dbg64_str(what);
        dbg64_str("\n");
        dbg64_line_end64();
        return -1;
    }
    if (vfs64_write(path, blob, (int)len) != (int)len) {
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] FAILED reason=write path=");
        dbg64_str(path);
        dbg64_str("\n");
        dbg64_line_end64();
        return -1;
    }
    dbg64_line_begin64();
    dbg64_str("[ELF64] install ok path=");
    dbg64_str(path);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)len);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// 三份动态链接产物（/lib 目录 + 两个文件 + 主程序）幂等安装到 VimtuFS2
static int dynlink64_install64() {
    (void)vfs64_mkdir64(DYNLINK_LIBDIR64);        // 已存在 -> 返回非 0，无所谓
    int rc = 0;
    rc |= dynlink64_install_file64(DYNLINK_INTERP64, "ldvimtu.so");
    rc |= dynlink64_install_file64(DYNLINK_LIB64, "libfoo.so");
    rc |= dynlink64_install_file64(DYNLINK_MAIN64, "dynhello.elf");
    return rc;
}

// 等一个进程退出（有界）：返回 1 = 已退出（*out_code 有效），0 = 超时
static int dynlink64_wait64(int pid, uint32_t max_ticks, int* out_code) {
    const uint64_t t0 = g_ticks64;
    while (g_ticks64 - t0 < (uint64_t)max_ticks) {
        const int st = k64_proc_state_of64(pid);
        if (st == (int)PROC64_EXITED) {
            for (int i = 0; i < PROC64_MAX; i++) {
                Proc64Info in;
                if (proc64_info64(i, &in) == 0) continue;
                if ((int)in.pid == pid) { if (out_code) *out_code = in.exit_code; break; }
            }
            return 1;
        }
        if (st < 0) break;                        // 进程没了（理论上不该）
        task_sleep64(2);
    }
    return 0;
}

// 启动期演示：跑 /dynhello.elf（真进程；PT_INTERP -> 内核先装 /lib/ldvimtu.so）
// 打点（tests/dynlink64_test.py grep）：
//   [DYNLINK] launch path=/dynhello.elf pid=<n>
//   [DYNLINK] done pid=<n> exited=<0|1> code=<n> ticks=<n>
//   [DYNLINK] PASS  /  FAILED reason=<create|start|timeout|code>  /  skipped (…)
static void dynlink64_demo64(const char* path) {
    const char* p = (path && path[0] == '/') ? path : DYNLINK_MAIN64;
    if (!user64_available64()) {
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] skipped (user window unavailable on this boot path)\n");
        dbg64_line_end64();
        return;
    }
    if (dynlink64_install64() != 0) return;
    if (!proc64_isolate64()) {
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] skipped (shared address space mode)\n");
        dbg64_line_end64();
        return;
    }
    const int pid = proc64_create64("dynhello", 0);
    if (pid <= 0) {
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] FAILED reason=create\n");
        dbg64_line_end64();
        return;
    }
    if (proc64_start_elf64(pid, p) != 0) {
        if (proc64_find64(pid)) proc64_destroy64(pid);
        dbg64_line_begin64();
        dbg64_str("[DYNLINK] FAILED reason=start path=");
        dbg64_str(p);
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    dbg64_line_begin64();
    dbg64_str("[DYNLINK] launch path=");
    dbg64_str(p);
    dbg64_str(" pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_nl();
    dbg64_line_end64();

    const uint64_t t0 = g_ticks64;
    int code = -1;
    const int exited = dynlink64_wait64(pid, (uint32_t)PIT_HZ_64 * 10u, &code);
    if (!exited) (void)proc64_kill64(pid, 9);
    if (proc64_find64(pid)) proc64_destroy64(pid);
    dbg64_line_begin64();
    dbg64_str("[DYNLINK] done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)(exited ? 1 : 0));
    dbg64_str(" code=");
    if (code < 0) dbg64_putc('-');
    dbg64_dec((uint64_t)(code < 0 ? -code : code));
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_nl();
    dbg64_line_end64();
    dbg64_line_begin64();
    if (exited && code == 0) {
        dbg64_str("[DYNLINK] PASS\n");
    } else {
        dbg64_str("[DYNLINK] FAILED reason=");
        dbg64_str(exited ? "code" : "timeout");
        dbg64_nl();
    }
    dbg64_line_end64();
}

// FPU/xmm 回归：同一个 ELF（/xmmsse.elf）起**两个**真进程，各自把 xmm0..15 初始化成
// pid 相关的模式、循环 300 轮（每轮 +1 并 nanosleep 让出 CPU），每 10 轮核对一次自己的
// 16 个 xmm 是否还是"自己的值"。两个进程交替运行 —— 内核若在任务切换处不保存/恢复
// xmm+MXCSR，双方立刻互相污染，程序会打印 ok=0 并以退出码 1 结束。
// 打点（tests/dynlink64_test.py grep）：
//   [TASK64] fpu demo spawn A=<pidA> B=<pidB>
//   [TASK64] fpu demo A=<codeA> B=<codeB> PASS|FAIL
static void fpu64_demo64(const char* path) {
    const char* p = (path && path[0] == '/') ? path : XMM64_PATH64;
    if (!user64_available64()) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] fpu demo skipped (user window unavailable)\n");
        dbg64_line_end64();
        return;
    }
    if (dynlink64_install_file64(p, "xmmsse.elf") != 0) return;
    if (!proc64_isolate64()) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] fpu demo skipped (shared address space mode)\n");
        dbg64_line_end64();
        return;
    }

    int pids[2] = { -1, -1 };
    int spawned = 0;
    for (int k = 0; k < 2; k++) {
        const int pid = proc64_create64(k ? "xmmB" : "xmmA", 0);
        if (pid <= 0) break;
        if (proc64_start_elf64(pid, p) != 0) {
            if (proc64_find64(pid)) proc64_destroy64(pid);
            break;
        }
        pids[k] = pid;
        spawned++;
    }
    if (spawned < 2) {
        for (int k = 0; k < 2; k++) if (pids[k] > 0 && proc64_find64(pids[k])) proc64_destroy64(pids[k]);
        dbg64_line_begin64();
        dbg64_str("[TASK64] fpu demo spawn FAILED (cannot create 2 procs)\n");
        dbg64_line_end64();
        return;
    }
    dbg64_line_begin64();
    dbg64_str("[TASK64] fpu demo spawn A=");
    dbg64_dec((uint64_t)pids[0]);
    dbg64_str(" B=");
    dbg64_dec((uint64_t)pids[1]);
    dbg64_nl();
    dbg64_line_end64();

    int codes[2] = { -1, -1 };
    int exited[2] = { 0, 0 };
    for (int k = 0; k < 2; k++) exited[k] = dynlink64_wait64(pids[k], (uint32_t)PIT_HZ_64 * 15u, &codes[k]);
    for (int k = 0; k < 2; k++) {
        if (!exited[k]) (void)proc64_kill64(pids[k], 9);
        if (proc64_find64(pids[k])) proc64_destroy64(pids[k]);
    }
    const int pass = (exited[0] && exited[1] && codes[0] == 0 && codes[1] == 0);
    dbg64_line_begin64();
    dbg64_str("[TASK64] fpu demo A=");
    dbg64_dec((uint64_t)(uint32_t)codes[0]);
    dbg64_str(" B=");
    dbg64_dec((uint64_t)(uint32_t)codes[1]);
    dbg64_str(pass ? " PASS\n" : " FAIL\n");
    dbg64_line_end64();
}

#endif


#ifndef VIMTU_INSTALLER_MEDIA
// ==================== ★ A4-5：信号投递演示（/sig64.elf）+ Ring 3 编辑器（/bin/edit）====================
// 为什么在 kernel64.cpp：这两段是**启动期演示**（幂等装卷 + 建进程 + 有界等待 + 打点），
//   与其它演示（/proc64.elf、/evshm.elf、/musl_hello.elf）同一条纪律：
//   * 信号逻辑本身在 kernel/sig64.cpp；这里只负责"跑起来 + 看结果"；
//   * /sig64.elf 的字节**不在内核里**（交付 = 系统卷里的文件 /sig64.elf；空夹具盘时从
//     构建期"原始区"取字节装进卷 —— 见 kernel/demo64.h）；
//   * /bin/edit **不进内核镜像**（卷里的文件，tools/edit_pack_win.py 写的）—— 内核只按路径
//     去卷里找，找不到就如实打一行 skipped（绝大多数夹具盘没有它）。
static int sig64_install64(const char* path) {
    uint32_t bytes = 0;
    const uint8_t* blob = demo64_blob_find64(path, &bytes);
    if (!blob || bytes < 64) { dbg64_str("[SIG64] install FAILED reason=blob\n"); return -1; }
    const int sys = vfs64_system_slot64();
    if (sys < 0) { dbg64_str("[SIG64] install FAILED reason=system-slot\n"); return -1; }
    uint32_t t = 0, sz = 0;
    if (vfs64_stat_on64(sys, path, &t, &sz) == 0) {
        dbg64_line_begin64();
        dbg64_str("[SIG64] install skipped (exists) path=");
        dbg64_str(path);
        dbg64_str(" size=");
        dbg64_dec(sz);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    const int w = vfs64_write_on64(sys, path, blob, (int)bytes);
    if (w != (int)bytes) { dbg64_str("[SIG64] install FAILED reason=write\n"); return -1; }
    dbg64_line_begin64();
    dbg64_str("[SIG64] install ok path=");
    dbg64_str(path);
    dbg64_str(" bytes=");
    dbg64_dec(bytes);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
// /sig64.elf 是**真进程**（fork + signal + wait4 + 用户态异常），有界等待（30 秒）。
// 额外做一件事（终端 Ctrl+C 的端到端证据）：轮询演示进程的 SIGINT handler —— 一旦装好，就调
//   sig64_tty_int64()（**与终端窗口按键同一条路径**：前台进程组 -> SIGINT，打点 src=tty-int）。
//   为什么要这个握手：演示进程自己 setpgid(0,0) 登记成前台作业（见 kernel/sig64.h），必须等它
//   把 handler 装好再打，否则默认动作会把它打死（那是另一条语义）。
// 进程"是否已退出"怎么判：proc64_sig_state_of64(pid) 在 EXITED/FREE 时返回 nullptr —— 这就是
//   信号模块给的可见性（内核这侧不需要动进程表内部）。
// ★ v0.9.33：**系统盘**的解析结果（drive + 主分区起始 LBA）。
//   为什么要有它：旧代码在好几处写死 `drive 0`，而 AHCI-only / NVMe-only 的机器上
//   系统盘在 8/16 号槽，drive 0 上是空的 —— 那些路径会全部失败（详见 os_boot_path 里的挂载逻辑）。
//   由 os_boot_path 在挂载成功后填好；-1 = 还没解析出来。
static int      g_sys_drive64 = -1;
static uint32_t g_sys_lba64   = 0;
// 调这一层的通用入口：解析过就用解析结果，没解析过就退老行为（drive 0 + 常量 LBA）。
static int      sys_drive_or0_64(void) { return (g_sys_drive64 >= 0) ? g_sys_drive64 : 0; }
static uint32_t sys_lba_or_main_64(int drive) {
    return (g_sys_drive64 >= 0 && g_sys_lba64) ? g_sys_lba64 : app64_main_part_lba64(drive);
}

// ★ v0.13.1（B1）：FHS 基础软链接的**运行时**自检。
//   为什么必须放在内核里跑，而不是靠用户态敲一条命令取证：
//     `/lib64` 与 `/sbin` **不在** kPathAlias 里，所以 `/lib64/wm.elf` 这条路径的**中间段**
//     必须由 path_resolve_raw 真的把 link 展开成 `/usr/lib` 才能命中 —— 这是 B1 新能力唯一的
//     可观测运行时证据；用 shell 敲命令还得点击/键盘，不如开机自检干净、可复现。
//   同时反向验证"三层兜底第 1 层仍然优先"：`/bin/vpm` 走的是别名（/bin/ → /usr/bin/），
//     它的 stat 也必须成功 —— 免得我们为了加 link 而把别名层弄坏。
//   判据（tests/fhs64_test.py 按这一行 grep，格式勿改）：
//     [FHS] selftest link=/lib64 target=/usr/lib readlink=1 midstat=1 aliasstat=1 ok=1
//   无卷（夹具盘 / 无盘启动）时只打一行 skipped，**不打 FAIL**，避免污染别的测试的成功判据。
static void fhs64_selftest64() {
    Vfs64Info64 root_inf;
    if (vfs64_stat64("/", &root_inf) != 0) {
        dbg64_str("[FHS] selftest skipped (no system volume)\n");
        return;
    }
    // ① readlink("/lib64")：必须返回 link 的目标（proves 盘上真有 type=3 的 link）
    char tgt[64];
    const int rl = vfs64_readlink64("/lib64", tgt, (int)sizeof(tgt) - 1);
    if (rl > 0) tgt[rl] = 0; else tgt[0] = 0;
    // ② stat("/lib64/wm.elf")：**中间段**是 link，走 path_resolve_raw 的新展开路径
    Vfs64Info64 mid_inf;
    const int mid_st = vfs64_stat64("/lib64/wm.elf", &mid_inf);
    // ③ stat("/bin/vpm")：走别名（第 1 层兜底），确认别名没被 link 能力破坏
    Vfs64Info64 alias_inf;
    const int alias_st = vfs64_stat64("/bin/vpm", &alias_inf);
    const int have_link = (rl > 0) ? 1 : 0;
    dbg64_line_begin64();
    dbg64_str("[FHS] selftest link=/lib64 target=");
    dbg64_str(have_link ? tgt : "-");
    dbg64_str(" readlink=");
    dbg64_dec((uint64_t)have_link);
    dbg64_str(" midstat=");
    dbg64_dec((uint64_t)(mid_st == 0 ? 1 : 0));
    dbg64_str(" aliasstat=");
    dbg64_dec((uint64_t)(alias_st == 0 ? 1 : 0));
    dbg64_str(" ok=");
    // 通过 = link 存在 + 中间段能一路走到底（别名那条另算，它由别的测试覆盖）
    dbg64_dec((uint64_t)((have_link && mid_st == 0) ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
}
static void sig64_demo64(const char* path) {
    if (!user64_available64()) return;
    if (vfs64_mount_system64(sys_drive_or0_64(), sys_lba_or_main_64(sys_drive_or0_64())) != 0) {
        dbg64_str("[SIG64] demo skipped (no system volume)\n");
        return;
    }
    if (sig64_install64(path) != 0) return;
    const int sf = sig64_selftest64();
    dbg64_line_begin64();
    if (sf == 0) {
        dbg64_str("[SIG64] selftest PASS\n");
    } else {
        dbg64_str("[SIG64] selftest FAIL mask=");
        dbg64_dec((uint64_t)sf);
        dbg64_nl();
    }
    dbg64_line_end64();
    const int pid = proc64_create64("sigdemo", 0);
    if (pid < 0) { dbg64_str("[SIG64] demo skipped (create failed)\n"); return; }
    if (proc64_start_elf64(pid, path) != 0) {
        proc64_destroy64(pid);
        dbg64_str("[SIG64] demo skipped (start failed)\n");
        return;
    }
    dbg64_line_begin64();
    dbg64_str("[SIG64] demo start pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" path=");
    dbg64_str(path);
    dbg64_nl();
    dbg64_line_end64();
    const uint64_t t0 = g_ticks64;
    int tty_done = 0;
    for (;;) {
        Sig64State64* st = proc64_sig_state_of64(pid);
        if (!st) break;                                    // 已退出（EXITED/FREE）
        if (!tty_done && st->handler[SIG64_INT] > 1) {      // handler 装好了 -> 模拟终端 Ctrl+C
            (void)sig64_tty_int64();
            tty_done = 1;
        }
        if ((g_ticks64 - t0) > (uint64_t)PIT_HZ_64 * 30u) break;   // 30 秒上限（防挂死）
        task_sleep64(2);
    }
    const int exited = (proc64_sig_state_of64(pid) == nullptr) ? 1 : 0;
    if (!exited) (void)proc64_kill64(pid, 9);
    if (proc64_find64(pid)) proc64_destroy64(pid);
    dbg64_line_begin64();
    dbg64_str("[SIG64] demo done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)exited);
    dbg64_str(" tty_int=");
    dbg64_dec((uint64_t)tty_done);
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_str(" log_suppressed=");
    dbg64_dec(sig64_suppressed64());
    dbg64_nl();
    dbg64_line_end64();
}
// ---- 编辑器：/bin/edit 在卷里（不在内核里）。跑两轮（都由测试注入按键）：
//   阶段 a：/etc/edit64_test.txt（小文件：改字符 -> Ctrl+S -> Ctrl+C -> Ctrl+S -> Ctrl+Q）
//   阶段 b：/tcc/demo/edit1m.txt（1 MiB：只移动/翻页，不保存 -> 卷里那份必须逐字节不变）
// 缺 /bin/edit 或测试文件就只打一行 skipped（**不假装跑过**）。
// ★ 修复（③）：演示"有没有外部驱动"的判定。edit64 的钥匙是外部注键（QEMU monitor sendkey）。
//   旧缺陷：没人注键时交互式编辑器（/bin/edit）一直等键，`edit64_one64` 的等待循环**只有
//   120s 超时这一个退出条件** —— 于是完整系统卷上每一相都空等满 120s（a+b = 240s），
//   启动期看起来"卡死在 [EDIT64] demo phase=a"（实测：phase a 30001 ticks = 120.004s）。
//   修法：本相开始后 grace 秒内**没有任何按键** -> 判定"没人驱动"，不再空等（日志如实写 driven=0）；
//   一旦收到过按键（edit64_test 的注键都在 1s 内到）就恢复原来的长超时行为，测试不受影响。
static int g_edit64_driven = 0;
static void edit64_one64(const char* bin, const char* file, const char* tag, uint32_t timeout_sec) {
    uint32_t t = 0, sz = 0;
    if (!bin || vfs64_stat(bin, &t, &sz) != 0) return;
    if (file && vfs64_stat(file, &t, &sz) != 0) return;
    const int pid = proc64_create64("edit", 0);
    if (pid < 0) { dbg64_str("[EDIT64] demo skipped (create failed)\n"); return; }
    const char* av[3];
    av[0] = bin; av[1] = file; av[2] = nullptr;
    if (proc64_start_elf64_argv64(pid, bin, av, (uint32_t)(file ? 2 : 1)) != 0) {
        proc64_destroy64(pid);
        dbg64_str("[EDIT64] demo skipped (start failed)\n");
        return;
    }
    dbg64_line_begin64();
    dbg64_str("[EDIT64] demo phase=");
    dbg64_str(tag);
    dbg64_str(" start pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" file=");
    dbg64_str(file ? file : "?");
    dbg64_nl();
    dbg64_line_end64();
    const uint64_t t0 = g_ticks64;
    const uint32_t k0 = kbd_events64();
    const uint32_t grace_sec = 12u;     // 没人注键的宽限期（真注键在 ready 后 <1s 就到）
    int exited = 0;
    for (;;) {
        Sig64State64* st = proc64_sig_state_of64(pid);
        if (!st) { exited = 1; break; }
        if (kbd_events64() != k0) g_edit64_driven = 1;     // 有外部注键 -> 正常演示
        const uint64_t el = g_ticks64 - t0;
        if (!g_edit64_driven && el > (uint64_t)PIT_HZ_64 * grace_sec) break;   // ★ 没人驱动：不空等满超时
        if (el > (uint64_t)PIT_HZ_64 * (uint64_t)timeout_sec) break;
        task_sleep64(2);
    }
    if (!exited) (void)proc64_kill64(pid, 9);
    if (proc64_find64(pid)) proc64_destroy64(pid);
    dbg64_line_begin64();
    dbg64_str("[EDIT64] demo phase=");
    dbg64_str(tag);
    dbg64_str(" done exited=");
    dbg64_dec((uint64_t)exited);
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_str(" driven=");
    dbg64_dec((uint64_t)(g_edit64_driven ? 1 : 0));
    dbg64_str(" keys=");
    dbg64_dec((uint64_t)(kbd_events64() - k0));
    dbg64_nl();
    dbg64_line_end64();
}
static void edit64_demo64(const char* bin) {
    if (!user64_available64()) return;
    if (vfs64_mount_system64(sys_drive_or0_64(), sys_lba_or_main_64(sys_drive_or0_64())) != 0) {
        dbg64_str("[EDIT64] demo skipped (no system volume)\n");
        return;
    }
    uint32_t t = 0, sz = 0;
    if (vfs64_stat(bin, &t, &sz) != 0) {
        dbg64_line_begin64();
        dbg64_str("[EDIT64] demo skipped (no /bin/edit in this volume) path=");
        dbg64_str(bin);
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    g_edit64_driven = 0;
    edit64_one64(bin, "/etc/edit64_test.txt", "a", 120u);
    if (!g_edit64_driven) {
        // ★ 修复（③）：没人注键 -> 这不是"演示"，别把启动期拖成分钟级（原来两相各等满 120s）。
        dbg64_str("[EDIT64] demo stopped (no input driver; interactive phase b skipped)\n");
        return;
    }
    edit64_one64(bin, "/tcc/demo/edit1m.txt", "b", 120u);
}
#endif

// ★ v0.9.2：启动屏"能不能画测试图/跑绘图演示"的总开关。
//   用户要求（原文）："进入锁屏前，屏幕上绝对不允许出现任何旧的彩色测试图！"
//   因此这些**只在验收时需要**的东西改成 opt-in：唯一的开启途径是 QEMU 里显式给
//   fw_cfg 文件 opt/vimtu/probe 且带 demos=1（tests/*.py 用）；真机 / VMware / 默认启动
//   一律 0 —— virtio-gpu 只"静默接管显示"（不画图案）、ring3 绘图演示不跑、控制台照常滚。
//
//   开关只影响"画什么"，不影响"打什么"：所有打点行仍然是验收判据。
static int boot_probe64() {
    static int cached = -1;
    if (cached < 0) cached = fb64_fwcfg_flag64("opt/vimtu/probe", "demos", 0) ? 1 : 0;
    return cached;
}
#ifndef VIMTU_INSTALLER_MEDIA
// ==================== Rust 模块（gui_rs crate）：设计 Token + 主题配色 ====================
// 位置与理由：
//   1) 只在**系统内核**里链接 gui_rs.o（安装介质内核不链，见 build64.sh），所以本段必须
//      待在 `#ifndef VIMTU_INSTALLER_MEDIA` 里 —— 安装程序内核编不到这些调用；
//   2) Rust 侧导出的是 `#[no_mangle] extern "C"` 符号，C++ 必须在**文件作用域**声明
//      （块作用域上的 linkage 说明符 clang 不接受：实测 "expected unqualified-id"）；
//      声明都集中在 kernel/rust64.h，这里只放钩子与启动打点。
// 打点格式（自动验收 grep，勿改）：[RUST64] tokens ok themes=N accent=#RRGGBB selftest PASS
extern "C" void rust64_panic_hook64(const uint8_t* msg, uint32_t len) {
    // panic64_bsod64 不返回；万一它返回了，Rust 侧自己还有 `cli; hlt` 兜底。
    (void)len;
    dbg64_str("[RUST64] panic hook: ");
    if (msg) dbg64_str((const char*)msg);
    dbg64_nl();
    panic64_bsod64("RUST64 panic", (uint64_t)(uintptr_t)msg);
}

// 小工具：打 6 位大写十六进制（accent 色值；dbg64_hex64 是固定 16 位宽，不适合这里）
static void rust64_print_hex6_64(uint32_t v) {
    static const char* H = "0123456789ABCDEF";
    char buf[7];
    for (int i = 5; i >= 0; i--) { buf[i] = H[v & 0xF]; v >>= 4; }
    buf[6] = 0;
    dbg64_str(buf);
}

// 启动期调用一次：装 panic 钩子 + 跑 Rust 侧自检 + 打点。
// 注意"不改运行期状态"：rust64_tokens_init64() 的自检内部会保存/恢复当前主题。
static void rust64_boot_init64() {
    rust64_panic_hook_set64(&rust64_panic_hook64);   // Rust panic -> [RUST64] + 内核蓝屏
    const uint32_t st  = rust64_tokens_init64();     // 0 = Token/主题/配色计算自检全过
    const uint32_t cur = rust64_theme_current64();
    const uint32_t acc = rust64_accent_rgb64(cur);
    dbg64_line_begin64();
    dbg64_str("[RUST64] tokens ok themes=");
    dbg64_dec((uint64_t)rust64_theme_count64());
    dbg64_str(" accent=#");
    rust64_print_hex6_64(acc);
    dbg64_str(" selftest ");
    if (st == 0 && rust64_panicked64() == 0) {
        dbg64_str("PASS");
    } else {
        dbg64_str("FAIL mask=");
        dbg64_dec((uint64_t)st);
        dbg64_str(" panicked=");
        dbg64_dec((uint64_t)rust64_panicked64());
    }
    // 主题名（UTF-8，名字是稳定接口）：把 "当前主题 + 名字" 一起留在启动日志里
    dbg64_str(" theme=");
    dbg64_dec((uint64_t)cur);
    dbg64_str(" name=");
    {
        uint8_t name[32];
        const uint32_t n = rust64_theme_name64(cur, name, sizeof(name));
        for (uint32_t i = 0; i < n && i < (uint32_t)sizeof(name); i++) dbg64_putc((char)name[i]);
    }
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ 本批：直接跑的演示 blob（从"原始区"取字节）====================
// 四份"直接跑"的演示程序（demo64 / hello_c / libctest_c / fbdemo）的字节已搬出内核二进制：
// 交付 = 系统卷里的 /bin/*.bin（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；
// 启动期这里从构建期"原始区"取字节（见 kernel/demo64.h）—— 空夹具盘也照跑，找不到就如实 skipped。
//   kind: 0 = user64_run_blob64（只读代码页，汇编版 demo64）
//         1 = user64_run_capp64（可写代码页，C 版程序）
//         2 = user64_run_fbdemo64（A1 汇编版绘图）
//         3 = user64_run_fbdemo_capp64（A2 C 版绘图）
static void k64_run_raw_demo64(const char* path, const char* name, int kind) {
    uint32_t sz = 0;
    const uint8_t* b = demo64_blob_find64(path, &sz);
    if (!b || sz == 0) {
        dbg64_line_begin64();
        dbg64_str("[USER64] demo skipped (no blob in raw region) path=");
        dbg64_str(path);
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    if (kind == 0)      (void)user64_run_blob64(b, sz, name);
    else if (kind == 1) (void)user64_run_capp64(b, sz, name);
    else if (kind == 2) (void)user64_run_fbdemo64(b, sz);
    else                (void)user64_run_fbdemo_capp64(b, sz);
}

[[noreturn]] static void os_boot_path(const BootInfo* bi) {
    dbg64_str("[OS] booted from installed disk (system kernel, no installer)");
    dbg64_nl();
    // ---- 中断路由：优先 LAPIC + IOAPIC 接管（APIC）；拿不到就留在 8259 PIC。
    // 位置理由（为什么放在 os_boot_path 的第一件事）：
    //   1) 它在 kmain64 的 M0 门（"[LM64] PIT IRQ OK"）之后 —— 先证明 8259 路径本身是通的，
    //      再切换；万一 APIC 有 bug，串口日志能区分"本来就不通"和"切换切坏了"。
    //   2) 它在 ata64_init64()/task_start64() 之前 —— 键盘、鼠标、ATA 的 IRQ 注册与自检
    //      全部发生在 APIC 已接管之后，这些设备自己的 selftest 就顺带验收了 IOAPIC 路由
    //      （[ATA64] irq14 selftest PASS 要求 IRQ14 真的到达）。
    //   3) 只在系统内核调用：apic64.cpp 不进安装介质的链接（build64.sh），安装链保持纯 PIC。
    // 拿不到 ACPI/LAPIC/IOAPIC 或自检失败时，apic64_init64() 内部**自动保持/退回 PIC**
    // 并打印 unavailable 行，系统照常启动、桌面照常起来（硬要求）。
    (void)apic64_init64();
    // ---- SMP：启动 AP（多核第一阶段：只要求"AP 真的起来并且不捣乱"）----
    // 位置：apic64_init64() **之后**（ICR/LAPIC 已经可用、EOI 走 LAPIC）、task_start64()
    //       **之前**（调度器仍是单核；AP 起来后只 cli+hlt 停住，不参与调度）。
    // 只在 APIC 模式下做：还在 PIC 回退模式时直接跳过并说明（PIC 没有 ICR，也没有 SIPI）。
    // 只在系统内核调用：smp64.cpp/smp64.o/ap_trampoline64.o 都不进安装介质的链接。
    // 任何前置条件不满足（拿不到 MADT 的 APIC ID、跳板页没映射、自检失败…）都会在
    // smp64_init64() 内部优雅跳过 —— 绝不挂在启动里、绝不变砖。
    if (g_irq_mode64 == IRQ_MODE64_APIC) {
        (void)smp64_init64();
    } else {
        dbg64_line_begin64();
        dbg64_str("[SMP] skipped (irq mode = pic)");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ---- ATA：注册/打开 IRQ14，之后读写走中断驱动等待 + 超时回退轮询（只读自检不写盘）----
    ata64_init64();
#ifndef VIMTU_INSTALLER_MEDIA
    // ---- ★ 本批（内核预算）：中文面（font_simhei_z = 733,584 B）外置后的**第一装载点** ----
    // 位置讲究：就在 ata64_init64() 之后 —— 从这一行起磁盘可读（原始区 blob 走 ata64_read），
    //   而**下一行之后的屏幕（display64/控制台/桌面）就会画中文**，所以中文面必须在这里就位。
    // 取不到（引导盘不是 PATA-0 之类）不算失败：下面 vfs 起来之后还有第二个装载点会重试，
    //   两个点都取不到才由 font_external_give_up64() 如实认输（[FONT64] cjk_ext_na=1，不 PANIC）。
    // 安装程序内核**不编这段**（它内嵌四份字体，向导在磁盘/卷成型前就要画中文）。
    (void)font_external_load64();
#endif
    // ---- 运行期显示层：模式清单（0x7400）+ 0x3DA 实测刷新率 + 与 EDID 首选时序对比 + 自检 ----
    // 位置：fb_init() 已经在 kmain 里跑过（本函数只读 fb 的物理分辨率兜底），g_ticks64 已在走；
    // 放在 task_start64() 之前 —— 探测本身不需要调度器，跑完再上线。
    // 边界：运行期 DDC 再探测**不做**（理由见 display64.h），打点里如实写 skipped。
    // ★ v0.9.22 修（实测缺陷）：EDID 解析必须**早于**显示层 —— 原来 display64_init64() 在这里跑，
    //   而 edid64_init64() 在 fb_init 之前的那一段（更靠后）才跑，于是显示层读到的永远是
    //   "g_edid.valid = false"：硬件检查报告里就是 `edid=n/a` / `src=none` —— 用户看到的
    //   "EDID none、只能盲猜分辨率" 有一半是这条**顺序**造成的（另一半是 UEFI 路径没读 EDID）。
    //   edid64_init64() 只读 BootInfo + 恒等映射里的 0x7600，不碰 fb / 不写硬件，这里调用是安全的。
    edid64_init64();
display64_init64();
    (void)display64_selftest64();
#ifndef VIMTU_INSTALLER_MEDIA
    // ★ v0.4.7（用户要求）：**不再显示硬件检查报告页**。启动时直接进"滚动的英文 Kernel Boot Log"
    //   （con64_boot_screen64 在 os_boot_path 末尾回放 dmesg）。硬件报告仍然存在，只是不再挡在
    //   启动路径上：设置页 -> 关于 -> 硬件检查报告里随时能看（hwui64_draw64），安装介质里也照旧画
    //   （kmain 的 #ifdef VIMTU_INSTALLER_MEDIA：装系统时那 5 秒诊断是需要的）。
    //   自检保留（纯逻辑，不刷屏）：它验的是"报告内容自洽"，与"要不要展示"无关。
    (void)hwui64_selftest64();
    // ==================== ★ v0.9.2：真·启动控制台（屏上第一段）====================
    //   用户要求：进锁屏之前屏上只允许出现"黑底白字的真控制台日志（逐行上滚）+ 启动动画 + 过渡"。
    //   位置：中文面已装载（font_external_load64）+ 显示层就绪（display64_init64）+ 等宽面可用之后，
    //     调度器和 ring3 演示**之前** —— 从这里起，后面每个阶段打出来的行都是**真的刚产生**的，
    //     由 con64_live_pump64() 逐行滚上屏（一条一行，不再"末尾一次性回放/攒 8 行批量滚"）。
    //   probe 模式（验收脚本要抓像素）下不画控制台：屏留给像素证据。
#endif
    // 调度器上线：任务 0 = 本流程（桌面消息循环），另建 kheart/kwork/ksum 三个内核线程。
    // 必须放在 gui64_run 之前 —— 之后不再返回。
    task_start64();
    con64_live_pump64();          // ★ v0.9.2 实时泵：把调度器上线的日志滚上屏
    // ---- 用户态（ring3）+ int 0x80：启动期跑一次真实用户程序（M3 起点）----
    // 位置有讲究：必须在 task_start64() 之后（调度器在线：TSS.rsp0 由它维护，用户程序
    // 也能被 PIT 抢占），且在 gui64_run() 之前（那之后不再返回）；跑完必须还能进桌面。
    syscall64_init64();                     // 装/确认 int 0x80 门（DPL=3）+ 自检
    // ★ 批次 C：先问"用户窗口到底能不能用" —— UEFI 路径下引导期页表属于固件且只读，
    //   用户窗口（要往 PML4[0]/PDPTE 里打开 U/S）根本建不起来（实测那一写就是 #PF err=3、
    //   cr2=固件 PML4）。所以那种情况下**整段 ring3 演示跳过**并只打一行说明，绝不假装成功。
    if (user64_available64()) {
        (void)user64_selftest64();
    (void)rand64_selftest64();              // ★ v0.12.3：CSPRNG 自检 -> [RAND64] selftest PASS              // 用户页/帧/选择子自检 -> [USER64] selftest PASS
        // ★ 本批（演示程序搬进系统卷）：四份"直接跑"的演示程序（demo64 / hello_c / libctest_c /
        //   fbdemo）的字节**不再内嵌**内核二进制 —— 交付 = 系统卷里的 /bin/*.bin
        //   （tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；启动期这里按路径从
        //   构建期"原始区"取字节跑（见 kernel/demo64.h，空夹具盘也照跑；坏/缺就如实 skipped）。
        k64_run_raw_demo64("/bin/demo64.bin", "demo64", 0);
        // ---- ★ A2：**C 写的**用户程序（我们自己的最小 libc + 自有 ABI 包装）----
        //   位置：紧跟 demo64、在 fbdemo 之前 —— 两个程序只打串口证据、不碰屏幕，所以不会挤掉
        //   下面 fbdemo 的像素证据窗口（tests/fbmap64_test.py 按 [FBDEMO] 同步抓屏）。
        //   入口用 user64_run_capp64：C 程序有**可写**的 .data/.bss（errno / printf 行缓冲 /
        //   malloc 竞技场），必须把代码页映射成可写（见 kernel/usermode64.cpp 的说明）。
        k64_run_raw_demo64("/bin/hello_c.bin", "hello_c", 1);
        k64_run_raw_demo64("/bin/libctest_c.bin", "libctest_c", 1);
        // ★ v0.13.1（B1）：FHS 自检**不在这里**——实测这里卷还没挂（上面三次 demo 读的是构建期
        //   原始区字节，不是卷），会打出 `[FHS] selftest skipped (no system volume)`。
        //   真正的调用点挪到 vfs64_mount_system64() 成功之后（见下面 `if (mounted)` 分支）。
        // ---- ★ A1/A2：用户态绘图演示（ring3 自己把画面画到屏幕上；内核只映射显存 + 提交区域）----
        //   位置：紧跟 demo64（同一个"用户窗口可用"分支）；顺序上在 app64/elf64/proc64 演示之前，
        //   这样启动期的像素证据（tests/fbmap64_test.py）落在屏幕还没被别的阶段重画的时候。
        //   演示期间内核侧绘制/提交关闭（fb_kernel_paint64(0)，由 user64_run_fbdemo64 切换）：
        //   屏幕上那一条色带**只**由用户程序画 —— 这就是"这确实是用户程序在画"的证据。
        //   ★ A2 起默认跑 **C 版**（user/apps/fbdemo.c，构建期编成 blob；见 build64.sh 的
        //     VIMTU_USER_FBDEMO 开关）；VIMTU_USER_FBDEMO_ASM=1 的构建改跑 A1 的汇编版
        //     （user/fbdemo.asm）。两版的可观测行为逐条一致（对照表见 user/apps/fbdemo.c 顶部）。
        // ★ v0.9.2：这两个演示就是"用户程序在屏上画一条彩色带"（tests/fbmap64_test.py 的像素证据），
        //   用户要求进锁屏之前屏上不许有任何彩色测试图 -> 改成 opt-in（probe=1 才跑）。
        if (boot_probe64()) {
#if VIMTU_USER_FBDEMO_ASM
            k64_run_raw_demo64("/bin/fbdemo64.bin", "fbdemo64", 2);
#else
            k64_run_raw_demo64("/bin/fbdemo_c.bin", "fbdemo_c", 3);
#endif
        } else {
            dbg64_line_begin64();
            dbg64_str("[FBDEMO] skipped reason=boot-screen-policy probe=0 (no test band on the boot screen)");
            dbg64_nl();
            dbg64_line_end64();
        }
    } else {
        dbg64_line_begin64();
        dbg64_str("[USER64] ring3 demos skipped (user window unavailable on this boot path)\n");
        dbg64_line_end64();
    }
    // ---- 用户态演示跑完，接着跑"从文件系统装出来"的应用（下面这段）----
    // ---- 可安装应用（VAP64）：挂载 VimtuFS2 -> 自检 -> 幂等安装内嵌 hello.vap -> 从盘上读出来跑一次 ----
    // 挂载参数 (drive, LBA) 的依据：
    //   drive = 0：primary master，与 store64_init64(0)/task 路径用的是同一块系统盘；
    //   LBA   = kernel/part64.h 定义的主分区起始 —— PART_MAIN_LBA = PART_BOOT_LBA(9) + PART_BOOT_SECS(8000)
    //           = 32528。安装引擎 part_create_standard()/part_install_step() 写进目标盘 MBR 的第 2 个
    //           分区项（type 0x07）起点就是这个值 —— 也就是说 kernel/memlayout64.h 的 store 裸盘
    //           保留区（ML64_STORE_LBA = 32528）与主分区起点**完全重叠**。所以下面的 store 初始化
    //           必须排在挂载之后：它先探测这个卷，优先把槽放进文件系统（/store.a、/store.b），
    //           没有卷才降级到裸盘槽区并打 WARN（见 kernel/store64.cpp 的载体说明）。
    //   app64_main_part_lba64() 先按同一条规则读 MBR 找 0x07 项（真盘换了布局也能跟上），
    //   读不到才退回上述常量。挂载失败/读不到时优雅降级：只打原因，install/launch 不跑、不崩，
    //   桌面起来后终端里仍可手动 `run`（VFS 若随后可用则命令可再试）。
    // ★ v0.9.26：光驱（ATAPI）-> ISO9660 只读卷：挂载 + 列根目录 + 自检。
    // 位置讲究（这是第二次上机后才改对的）：本段**不能**放在"系统卷挂载成功"的分支里 ——
    // 实测 q35（AHCI 控制器）上第一次 vfs64_mount_system64(drive 0) 会失败（那块盘不在 PATA 上），
    // 于是整段被跳过，日志里连 [CD64] scan 都没有。光盘能不能读与"系统卷挂没挂上"无关，
    // 所以放在挂载之前独立执行；后面的 drive64_scan64 会看到"ISO 卷已登记"再给它分配盘符。
    // 没有光驱的机器上 ata64_cd_count64() = 0，只多一行 [CD64] scan cds=0，零副作用。
        // ---- ★ v0.9.26：光驱（ATAPI）-> ISO9660 只读卷：挂载 + 列根目录 + 自检 ----
        // 位置讲究：必须在 drive64_scan64 **之前** —— 盘符层只在"ISO 卷已登记"时
        // 才给光盘分配字母（见 drive64.cpp 的光驱条目）。
        // 没有光驱的机器上 ata64_cd_count64() = 0，这一段一行日志都不打、零副作用。
        {
            const int cds = ata64_cd_count64();
            int isov = -1;
            for (int i = 0; i < cds && isov < 0; i++) {
                const int drv = ata64_cd_drive64(i);
                uint32_t cblocks = 0, cbytes = 0;
                const bool cap_ok = ata64_cd_capacity64(drv, &cblocks, &cbytes);
                dbg64_line_begin64();
                dbg64_str("[CD64] capacity idx=");
                dbg64_dec((uint64_t)i);
                dbg64_str(" drive=");
                dbg64_dec((uint64_t)(drv < 0 ? 0 : drv));
                dbg64_str(" blocks=");
                dbg64_dec(cap_ok ? cblocks : 0);
                dbg64_str(" bytes=");
                dbg64_dec(cap_ok ? cbytes : 0);
                dbg64_str(cap_ok ? " ok" : " unknown");
                dbg64_nl();
                dbg64_line_end64();
                Fs64Vol64 iv;
                isov = fs64_mount_iso64(i, &iv);
            }
            if (isov >= 0) {
                static Iso64Dirent64 ents[32];
                uint32_t cur = 0;
                const int n = iso966064_list64("/", ents, 32, &cur);
                for (int k = 0; k < n && k < 8; k++) {          // 只打前 8 条，避免刷屏
                    dbg64_line_begin64();
                    dbg64_str("[CD64] root name=");
                    dbg64_str(ents[k].name);
                    dbg64_str(" size=");
                    dbg64_dec(ents[k].size);
                    dbg64_str(ents[k].is_dir ? " dir=1" : " dir=0");
                    dbg64_nl();
                    dbg64_line_end64();
                }
                (void)iso966064_selftest64();
            }
        }

    // ★ v0.9.33（**真缺陷修复**）：系统卷不再写死 drive 0。
    //   旧代码是 `vfs64_mount_system64(0, app64_main_part_lba64(0))`，而这个文件里早就写着
    //   "实测 q35（AHCI 控制器）上第一次 vfs64_mount_system64(drive 0) 会失败（那块盘不在 PATA 上）"
    //   —— 也就是说**知道有这个问题，但没修**：AHCI-only / NVMe-only 的机器上，系统盘在 8/16 号槽，
    //   drive 0 上什么都没有，于是挂载失败 -> 盘符表/目录树/应用安装/桌面上的卷全都被跳过。
    //   实测证据（iconboot64_test ④：装到 AHCI 盘后只挂该盘）：串口 `[VFS64] mount_system FAILED (mount)`，
    //   而同一块盘用宿主侧解析器读出来是**完好的卷**（total=24,759、499 个文件）—— 卷没坏，是找错了盘。
    //   现在的顺序（既修 bug 又不改变老行为/不变慢）：
    //     ① drive 0（PATA 主盘）—— 既有夹具与日常盘都走这条，行为与日志一字不变；
    //     ② 仍失败则**遍历所有存在的盘**（PATA 0..3 / AHCI 8.. / NVMe 16..），
    //        按**每块盘自己的** MBR 0x07 项起始 LBA 试挂，并在成功时多打一段
    //        ` ... scanned=1`，让"换了控制器"这件事在日志里看得见（不静默降级）。
    {
        const int app_drive = 0;
        const uint32_t app_lba = app64_main_part_lba64(app_drive);
        // ★ 多卷：系统卷挂进 **0 号槽**并登记成"系统卷槽"（store64/config64/update64 固定写卷的依据），
        //   同时激活它 —— 之后 drive64_scan64 会给其余可浏览卷分配 1..3 号槽，D:/E: 就能真点进去。
        int sys_drive = app_drive;
        uint32_t sys_lba = app_lba;
        bool mounted = (vfs64_mount_system64(app_drive, app_lba) == 0);
        if (!mounted) {
            // ---- 兜底：按盘遍历（AHCI/NVMe-only 的机器靠这条活）----
            const int slots = ata64_drive_count64();
            for (int s = 0; s < slots && !mounted; s++) {
                const int d = ata64_slot_to_drive64(s);
                if (d <= 0) continue;                       // 0 号已经试过了
                const uint32_t lba = app64_main_part_lba64(d);
                if (lba == 0) continue;
                if (vfs64_mount_system64(d, lba) == 0) {
                    sys_drive = d;
                    sys_lba   = lba;
                    mounted   = true;
                    dbg64_line_begin64();
                    dbg64_str("[VFS64] mount_system drive=");
                    dbg64_dec((uint64_t)d);
                    dbg64_str(" scanned=1 (drive 0 had no VimtuFS2 volume; this disk is not on PATA)");
                    dbg64_nl();
                    dbg64_line_end64();
                }
            }
        }
        if (mounted) {
            g_sys_drive64 = sys_drive;
            g_sys_lba64   = sys_lba;
            // ---- 盘符/驱动器枚举 + 目录树打印（"此电脑"的数据来源；只读，不写盘）----
            // 位置讲究：必须在**挂载成功之后** —— C: 的判定依据就是"当前真正挂载的那个卷"
            // ---- 盘符/驱动器枚举 + 目录树打印（"此电脑"的数据来源；只读，不写盘）----
            // 位置讲究：必须在**挂载成功之后** —— C: 的判定依据就是"当前真正挂载的那个卷"
            // （见 kernel/drive64.h 的盘符规则）；再早调用只能退化成"按 MBR 0x07 猜"。
            //   drive64_scan64     ：枚举所有 PATA/AHCI/NVMe 盘 -> MBR 分区 -> 文件系统识别
            //   drive64_dump64     ：打印盘符表（自动验收 grep）
            //   drive64_selftest64 ：盘符唯一/容量自洽/幂等（[DRV64] selftest PASS）
            //   vfs64_tree_dump64  ：有界打印目录树（多级路径 + 类型/大小/mtime 的实测证据）
            (void)fat64_selftest64();                            // ★ 批次 K：写入器 + **新的只读读取器**离线自检
            (void)drive64_scan64();                              // （FAT32 分区的探测/挂载就在这一步）
            (void)fs64_selftest64();                             // ★ 批次 K：统一卷表 + FAT 只读语义自检
            vfs64_slots_dump64();                                // ★ 多卷：卷槽表（每槽 drive/起始 LBA/容量）
            drive64_dump64();
            (void)drive64_selftest64();
            // ★ v0.13.1（B1）：FHS 基础软链接的**运行时**自检 —— 必须在这里（挂载成功之后）。
            //   实测教训：放在 ring3 demo 之后是**错的**，那时卷还没挂（demo 读的是构建期原始区字节），
            //   于是自检只会打 `[FHS] selftest skipped (no system volume)` —— 判据永远 FAIL 却看不出原因。
            //   `/lib64` 不在 kPathAlias 里，所以 `stat(/lib64/wm.elf)` 只能靠中间段链接展开命中，
            //   这就是 B1 新能力的唯一运行时证据；`stat(/bin/vpm)` 反向确认别名层没被破坏。
            fhs64_selftest64();
            // ★ v0.9.29：预算 32 -> 64（实测缺陷：装好的盘根下多了 /efi、/apps 之后，32 项会在
            //   kaisi.png 处截断，fs_tree_test 阶段 4 就看不到 /apps 及其子文件 —— 判据要看的是
            //   **目录树本身**，不是打印预算。64 项覆盖整树；超出仍会打 truncated 标记，不静默丢）。
            (void)vfs64_tree_dump64("/", 64, 4);
            (void)explorer64_selftest64();                       // 文件管理器纯逻辑自检（单位换算/路径/滚动/历史栈）
            // ★ v0.11.6：先以 root 身份把 /Recycle(0777) 建好（普通用户建不了根目录），再跑往返自检
            (void)trash64_boot_ensure64(fs64_current_vol64());
            // ★ v0.12.1：以 root 幂等播种应用快捷方式（/apps/*.lnk）—— 图片查看器/MicroPython 这类
            //   "卷里的用户态程序"靠这份快捷方式进开始菜单（开始菜单读的是快捷方式目录，不是写死的表）。
            (void)app64_boot_seed_shortcuts64();
            (void)trash64_selftest64();                          // ★ v0.11.6：回收站往返自检（put/list/restore/purge）
            (void)deskdir64_selftest64();                        // ★ v0.11.7：桌面文件夹路径拼接/唯一名（不碰盘）
            // ★ v0.12.0：**先开硬件位，再自检**。v0.11.8/v0.11.9 的顺序反了（自检在前、初化在后），
            //   于是自检时 CR0.WP 还没被置上 -> 日志里那句 "wp leak detected ... reassert" 其实是
            //   "自检跑在初化之前"，不是"启动期某条路径把 WP 清了"。证据：那次读到的 cr0=0x80000011
            //   正好是 boot/loader64.asm 打开分页时写的值（PG|ET|PE，本来就没有 WP 位）。
            //   顺序修正后这一位才真的在判"有没有泄漏"；而且 WP/SMEP/SMAP 现在**不分启动路径**都开
            //   （原来那行在 user64_available64() 分支里，UEFI 路径整层都没开）。
            (void)iso64_init64();                                 // 打开 CR0.WP + CR4.SMEP/SMAP（CPU 支持才开）
            (void)iso64_selftest64();                             // ★ v0.11.8：隔离自检（硬件位 + 地址审计，6 位）
            (void)app64_selftest64();
(void)app64_install_builtin64(sys_drive, sys_lba);   // 幂等：已装过则 skipped (exists)
            (void)elf64_selftest64();                            // 合法映像/坏样本自检（坏样本带 selftest 前缀）
(void)elf64_install_builtin64(sys_drive, sys_lba);   // 幂等：已装过则 skipped (exists)
            // ---- ring3 相关的一切都必须在"用户窗口可用"时才跑 ----
            // UEFI 路径下用户窗口建不起来（固件页表只读），VAP64/ELF64 启动器与多进程演示
            // 都会在第一次映射用户页时失败；所以这里统一跳过并留一行说明（os_boot_path 上面
            // 已经把 demo64 也一起跳过了）。安装/自检这两步只碰 VFS，照常做。
            if (user64_available64()) {
                (void)app64_launch64("/hello.vap");              // 从文件系统读出 -> 校验 VAP64 -> ring3
                (void)elf64_run64("/hello.elf");
                // ---- 批次 C：多进程演示（进程级地址空间 + fork/execve/wait4/kill）----
                // 位置：在既有 ring3 演示之后、gui64_run 之前（那之后不再返回）；跑完必须还能进桌面。
                // 顺序有讲究：
                //   1) proc64_init64()：探测"引导期页表是不是我们自己的" -> 决定隔离模式（串口打点）；
                //   2) proc64_selftest64()：进程表/地址空间布局自检（PML4[511] 共享 + PDPT[4] 私有）；
                //   3) 幂等把内嵌 /proc64.elf 装进 VimtuFS2（供 fork 出的子进程 execve 自己）；
                //   4) proc64_demo64()：建 init 进程（自己的 CR3 + 自己的任务）跑完整演示，
                //      内核这侧只做有界等待 + 收尾。UEFI（固件页表）下会打一行诚实跳过。
                proc64_init64();
                // ★ v0.12.0：这里原来再开一次硬件位 —— 已移到上面（iso64_selftest64 之前）**无条件**跑，
                //   所以 UEFI 启动路径现在也开 WP/SMEP/SMAP（原来整层只在 user64_available64() 分支里）。
                (void)proc64_selftest64();
(void)proc64_install_builtin64(sys_drive, sys_lba);
                (void)proc64_demo64("/proc64.elf");
                // ---- 批次 D：ring3 pipe 演示（fork 后父子各持一端通信）----
                // 为什么单开一个程序：proc64_test 断言了上面那次 fork 的 pages=8，往 /proc64.elf 里
                // 加代码会挪动页数。这里跑的 /pipe64.elf 只做 pipe(22) + fork(57) + 读/写 + wait4(61)。
                (void)proc64_pipe_demo64("/pipe64.elf");
                // ---- ★ A5 前置：输入事件投递（自有 ABI 12）+ 共享内存缓冲（13/14）----
                // 事件层的结构体/队列自检先跑一次（布局 40B、满则丢最旧、焦点/捕获路由表）。
                // 位置：pipe 演示之后、slot 复用演示之前 —— 这两个演示都不碰输入/共享内存，
                // 而下面那段 fbdemo 的像素断言要求\"带外没有别的绘制\"，本演示只画一个矩形
                // （写在 fbdemo 之前，抓帧对比的两帧里都已经包含它，不影响那条断言）。
                {
                    const int evf = ev64_selftest64();
                    dbg64_line_begin64();
                    if (evf == 0) {
                        dbg64_str("[EV64] selftest PASS (event ABI 40B / ring drop-oldest / focus+capture)\n");
                    } else {
                        dbg64_str("[EV64] selftest FAIL mask=");
                        dbg64_dec((uint64_t)evf);
                        dbg64_nl();
                    }
                    dbg64_line_end64();
                }
(void)proc64_evshm_install64(sys_drive, sys_lba);   // 幂等：把 /evshm.elf 装进系统卷
                // ★ v0.9.2：这个演示会往屏上画一个矩形再 fb_flip（ipc64/userlib64 的像素证据）-> opt-in
                if (boot_probe64()) {
                    (void)proc64_evshm_demo64("/evshm.elf");        // shm_create/map + fb_flip + input_poll
                } else {
                    dbg64_line_begin64();
                    dbg64_str("[EVSHM] demo skipped reason=boot-screen-policy probe=0 (nothing is drawn on the boot screen)");
                    dbg64_nl();
                    dbg64_line_end64();
                }
                // ---- 批次 B：缺陷回归 —— kill 掉 ring3 进程后复用同一任务槽，必须还能进 ring3 ----
                // 位置在 proc64 演示之后、gui64_run 之前（跑完必须还能进桌面）；只走 BIOS 路径
                // （UEFI 下用户窗口不可用，上面这一整块已经被 user64_available64() 挡在外面）。
                ring3_slot_reuse_demo64("/spin.elf", 4);
                // ---- ★ A3：musl 静态程序（真进程 + ring3；"移植 musl libc"的第一块里程碑）----
                // 位置：整段 ring3 演示的**最后**一个（跑完还要能进桌面）。为什么排最后：
                //   proc64 的 fork/pipe/slotreuse 演示都对进程表/日志有断言（tests/proc64_test.py、
                //   tmgr_proc_test.py 等），musl 那段要多建/多收一个进程 —— 排最后最不容易搅动它们。
                musl64_demo64(MUSL64_PATH64);
                // ---- ★ A3 下半：动态链接（PT_INTERP）+ FPU/xmm 上下文切换回归 ----
                // 位置：同样排在整段 ring3 演示的最后（跑完还要能进桌面）。两者都会多建/多收
                // 进程（动态链接 1 个、FPU 回归 2 个），排最后最不容易搅动前面那些脚本的断言。
                //   dynlink64_demo64：/dynhello.elf —— 内核先装 /lib/ldvimtu.so（解释器），
                //     再由 ld.so 加载 /lib/libfoo.so、做三类重定位、调 DT_INIT/DT_INIT_ARRAY；
                //   fpu64_demo64：/xmmsse.elf 起两个进程交替跑 SSE（xmm0..15 + MXCSR 回归）。
                dynlink64_demo64(DYNLINK_MAIN64);
                fpu64_demo64(XMM64_PATH64);
                // ---- ★ A4-5：信号投递（/sig64.elf）+ Ring 3 编辑器（/bin/edit）----
                // 位置：整段 ring3 演示的最后（与 musl/dynlink/fpu 同一条纪律：多建进程的演示排最后，
                //   最不容易搅动前面那些脚本的断言）。两者都只打自己的 [SIG64]/[EDIT64] 行。
                //   * sig64：/sig64.elf 是**内嵌 blob**（objcopy，装进系统卷再跑）—— 任何系统内核
                //     启动都会有它，所以它自己必须快（~3 秒：handler 演示 + tty-int 自检）；
                //   * edit：/bin/edit **不在内核里**（卷里的文件）—— 只有带它的夹具（sysvol.img 系）
                //     才会跑；缺 /bin/edit 或 /etc/edit64_test.txt 就只打一行 skipped。
                sig64_demo64("/sig64.elf");
                edit64_demo64("/bin/edit");
                // ---- ★ A5：Wayland 基础骨架（surface/buffer/commit/seat + 最小合成器）----
                //   kernel/wl64.cpp 幂等把内嵌的 /wlclient.elf 装进系统卷，再以**真进程**跑它；
                //   客户端在用户态画进共享缓冲 -> wl_surface_commit -> 内核合成器把它画进后备缓冲
                //   并用 fb_user_flip64 上屏（可见区域 = 屏幕中央的一块面板）。
                //   位置：整段 ring3 演示的最后（多建/多收一个进程的场景排最后最不容易搅动前面那些
                //   脚本的断言）。两种模式见 wl64.h：卷里有 /etc/wl64_probe = 完整演示（验收脚本的
                //   夹具会写它，含 seat 监听），没有 = 短模式（2 帧，~1 s，别的脚本几乎不受影响）。
                (void)wl64_demo64("/wlclient.elf");
                // ---- ★ B-wm：把"图形"搬到 Ring 3 —— 用户态合成器 /bin/wm + 两个真客户端 ----
                //   内核只做映射/提交/输入（fb_map/fb_flip/input_poll + 22..26 号）；合成在用户态。
                //   交付纪律同 /wlclient.elf：**卷里的文件**（夹具写 /bin/wm.elf + /etc/wm_probe）；
                //   没有它就只打一行 [WL64] wm skipped，不进桌面之后也不改变任何行为。
                (void)wl64_wm64("/bin/wm.elf");
                // ---- ★ v0.9.12：DRM/KMS + evdev 的 ring3 验收程序（/bin/drmdemo.elf）----
                //   内核只负责按卷里的路径把它当**真进程**跑起来 + 有界等待（实现在
                //   kernel/drm64.cpp 的 drm64_demo64）。触发条件 = 卷里有 /etc/drm64_probe
                //   （与 /etc/wl64_probe、/etc/wm_probe 同一套夹具约定）：默认启动不多画一个像素、
                //   不多建一个进程。位置：整段 ring3 演示的**最后**（多建/多收一个进程的演示排
                //   最后最不容易搅动前面那些脚本的断言）。
                (void)drm64_demo64("/bin/drmdemo.elf");
    // ★ v0.9.19：VMware SVGA 阶段 1（真驱动设备：FIFO + SYNC + ENABLE + UPDATE）。
    //   放在这里而不是 GPU 枚举里：探针开关 /etc/gpu3d_probe 在卷上，得等 VFS 挂好；
    //   而且桌面已经起来，ENABLE 之后立刻能看出"显示有没有被弄坏"。
    (void)vmware64_svga_stage1_64();
    // ★ v0.9.34：呈现通路（脏矩形 SVGA_CMD_UPDATE）。**默认就配**（只配 FIFO，不写 ENABLE）：
    //   实测 VMware 在 RegisterMode 下靠影子屏呈现，不发 UPDATE 的话客人画什么屏上都没有
    //   （VNC 取证：整屏 99.8% 纯黑，把 LFB 改成不缓存之后仍然 99% —— 说明不是缓存问题）。
    //   非 VMware 机器上它直接返回 0 并打一行 skipped，行为一字不变。
    (void)vmware64_present_init64();
    // ★ v0.9.35：LFB 可见性二分探针（只有卷上有 /etc/gpu3d_probe 才亮；默认一个像素都不多画）
    (void)vmware64_lfbprobe_begin64();
    {
        uint32_t mt = 0, msz = 0;
        if (vfs64_stat("/etc/gpu3d_probe", &mt, &msz) == 0) fb64_mixprobe_arm64(6);
    }

            } else {
                proc64_init64();                                 // 仍然打点：mode=shared（如实）
                (void)proc64_demo64("/proc64.elf");              // 只打一行 "demo skipped (shared address space mode)"
                dbg64_line_begin64();
                dbg64_str("[APP64] ring3 launches skipped (user window unavailable on this boot path)\n");
                dbg64_line_end64();
            }
            // ---- 批次 B：FD 层自检（路径规范化 + 目录句柄）；终端文件命令与 ring3
            //      open/read/close 都走这一层（kernel/fd64.cpp）。放在 VFS 挂载成功之后。----
            (void)fd64_selftest64();
            // ---- ★ v0.12.20（工程三）：文件锁表的**记账**自检（不碰盘、不需要第二个进程）----
            //   它只证明"找锁、冲突判定、槽满边界"这三件事；真正的跨进程阻塞由 ring3 夹具
            //   （tests/flock64_test.py + `vpm lockprobe`）证明 —— 两条证据都写在交接单里。
            (void)flock64_selftest64();
            // ---- ★ 本批（任务/进程解耦 + clone 线程 + 真 futex）：两个新模块的**记账**自检 ----
            //   为什么放在这里：与 flock64 同一时机（VFS 挂上、调度器已起、ring3 还没开始跑用户程序），
            //   这时既有任务表也有进程表，但不该有任何等待者 —— 自检只摸"表结构与边界"，
            //   **不睡、不建任务、不碰用户内存**，所以不会在这里引入任何新的失败模式。
            //   失败只打点、绝不 PANIC（与既有的 selftest 口径一致：本内核的纪律是"如实标注"）。
            //   打点：[FUTEX] selftest PASS|FAIL mask=<n> / [MT] selftest PASS|FAIL mask=<n>
            (void)futex64_selftest64();
            (void)mt64_selftest64();
        } else {
            // ★ 批次 K：系统卷挂不上（例如"装好但主分区还没格式化"的盘）也**照常枚举盘符** ——
            //   FAT32 只读卷（ESP / U 盘）不依赖 VimtuFS2，文件管理器和终端仍然要能进去看。
            //   （C: 的判定退化成"第一个可浏览卷"；没有可浏览卷时照旧不给盘符。）
            dbg64_str("[APP64] boot: vfs64 mount failed -> install/launch skipped (terminal 'run' can retry)\n");
            dbg64_line_begin64();
            dbg64_str("[APP64] boot: drive scan without system volume (FAT32 read-only volumes still browsable)\n");
            dbg64_line_end64();
            (void)fat64_selftest64();                 // ★ 批次 K：只读读取器自检（写入器 + 内存卷往返 + LFN）
            (void)drive64_scan64();
            drive64_dump64();
            (void)drive64_selftest64();
            (void)fs64_selftest64();
            (void)explorer64_selftest64();
        }
    }
    // ---- 设置持久化 store：**必须放在 VFS 挂载之后** ----
    // 槽优先放在文件系统里（VimtuFS2 的 /store.a、/store.b，各 16KB = 一个槽）；
    // store64_init64 先探"卷挂没挂"（vfs64_stat("/")），挂上了就走 VFS 载体。放在挂载之前的话
    // 它探不到卷，只能降级到裸盘槽区 LBA 32528..32591（ML64_STORE_LBA，正好是主分区起点，
    // 会把 VimtuFS2 超级块/inode 覆盖掉）——那是本模块只留给"无卷"的兜底路径。
    // 这里只 init + 自检 + dump —— **不要 flush**：flush 会写盘且不可重入，启动早期不做。
    // 0 = primary master，与上面 app64/vfs64 挂载用的是同一块系统盘。
    store64_init64(sys_drive_or0_64());
    {
        const int sst = store64_selftest64();
        if (sst) {
            dbg64_str("[STORE64] selftest FAIL mask=");
            dbg64_dec((uint64_t)sst);
            dbg64_nl();
        }
    }
    store64_dump64();
    con64_live_pump64();          // ★ v0.9.2 实时泵：VFS/卷/store 这一段的日志
    // ---- 系统配置 / 会话策略 / 状态机 / 看门狗（本轮移植：config64 + session64 + sysstate64 + panic64）----
    // 顺序有讲究：
    //   1) config64_init64()：**必须在 store64_init64() 之后**（它读 store64 里 "cfg." 前缀的键）；
    //   2) session64_init64()：读会话策略（config64）并登记应用表；
    //   3) sysstate64：BOOT -> 注册模块（模块的 init 钩子只做**只读复核**，不重做上面的初始化）
    //      -> STARTING；RUNNING 由 gui64 的桌面首帧推进（见 kernel/gui64.cpp 主循环）；
    //   4) panic64_init64()：建看门狗任务（需要 task_start64() 已经跑过），桌面首帧时武装。
    config64_init64();
    // ==================== ★ v0.9.2：真·启动控制台（屏上第一段）====================
    //   用户要求：进锁屏之前屏上只允许出现"黑底白字的真控制台日志（逐行上滚）+ 启动动画 + 过渡"。
    //   位置：config64 就绪之后（boot.verbose 这个**持久化**开关必须真读得到 —— 早于 store64/config64
    //     调用的话，终端里 oot verbose off 会静默失效，这一步是踩过的坑）、调度器/设备演示之前。
    //   挂接时把 fb/font 就绪之前攒下的行逐行滚出（一行一次上滚），之后每个阶段结束由
    //   con64_live_pump64() 把这一段**真的刚产生**的行逐行滚上屏。
    //   probe 模式（验收脚本要抓像素）下不画控制台：屏留给像素证据。
    if (boot_probe64()) {
        dbg64_line_begin64();
        dbg64_str("[CON64] screen skipped reason=probe-mode (demos=1 keeps the screen for pixel evidence)");
        dbg64_nl();
        dbg64_line_end64();
    } else {
        (void)con64_boot_screen64(config64_get_bool64("boot.verbose", 1));
    }
    session64_init64();
    // ★ 本批（P1c）：多用户骨架（/etc/users.db + /home/<用户> + root 隐藏记录 + 引导用户）。
    //   位置讲究：必须在 vfs64 挂载系统卷之后（写 /etc/users.db）、config64_init64() 之后
    //   （读 ui.login.last），且在任何"要登录"之前的启动阶段；它自己会打 [USER64] userdb 行。
    userdb64_init64();
    sysstate64_begin64();
    sys64_register_builtin64();
    // ★ 批次 A 后半：preload64 / update64 也要进模块表 —— 必须在 sysstate64_start64() **之前**
    //   注册（这样 STARTING 阶段会复核它们；注册在 STARTING 之后的话模块状态会停在 STOPPED/健康 DOWN）。
    //   它们的 init 钩子只做"模块已编入"的只读复核，真正的预热/检查在下面（gui64_run 之前）。
    preload64_init64();
    update64_init64();
    (void)sysstate64_start64();
    panic64_init64();
    // ---- 网络：e1000（轮询收发）+ ARP/ICMP 一次性探测 ----
    // 位置：store 之后、gui64_run 之前（那之后不再返回）；安装程序内核不链本模块（见 build64.sh）。
    // 说明：桌面消息循环没有全局 tick 钩子（不改 gui64.cpp 的实现结构），所以 net64_poll64()
    //   的定时轮询没挂进 gui64_run；桌面起来后收包靠终端 `ping` 命令内部的有界 poll 循环。
    //   无网卡/ARP/ICMP 超时只打 no link 行并返回负值，系统照常启动、自检不算失败。
    (void)net64_init64();
    // ---- ★ v0.12.4：HTTPS 探针钩子（**只**在验收夹具盘上触发）----
    // 为什么用"卷上的标志文件"而不是键盘去启动它：QEMU 的 sendkey 在 1 fps 的 GUI 下会丢字、
    //   也会吞掉长命令（v0.12.2 的两条下载判据就是因为这个一直是 UNVERIFIED）。验收脚本只要把
    //   /etc/tls_probe.on + /etc/tlsprobe.conf + /etc/ssl/certs/ca.pem 写进夹具卷，然后读串口即可。
    // 发行镜像里没有这个标志文件 -> 默认启动一个进程都不多建、一个像素都不多画（与
    //   /etc/wl64_probe、/etc/drm64_probe、/etc/gpu3d_probe 同一套夹具约定）。
    // 位置：net64_init64() 之后（探针要能收发）、gui64_run 之前（那之后不再返回）。
    // ★ v0.12.4（第二版，实测修正）：**必须走"真进程"路径**，不能用 elf64_run64 的同步单例装载器。
    //   证据：第一版在这里直接 app64_run_any64("/bin/httpsprobe")，串口上是
    //     [APP64] dispatch path=/bin/httpsprobe magic=elf64 -> elf64_run64
    //     [ELF64] reject reason=busy           <- 合成器 /lib/wm.elf 还活着，占着那份单例装载状态
    //     [TLS64] probe done rc=-1
    //   而终端 `run`/桌面双击走的都是下面这条（terminal64.cpp 的同款做法）：
    //     proc64_create64 + proc64_start_elf64 -> 每进程 CR3，互不干扰。
    {
        uint32_t pty = 0, psz = 0;
        if (vfs64_stat("/etc/tls_probe.on", &pty, &psz) == 0) {
            dbg64_line_begin64();
            dbg64_str("[TLS64] probe on flag=/etc/tls_probe.on -> run /bin/httpsprobe");
            dbg64_nl();
            dbg64_line_end64();
            int trc = -1;
            int tcode = -1;
            if (proc64_isolate64()) {
                panic64_watchdog_pause64();          // 探针最长要几十秒（DNS + TLS + 负向对照），别让看门狗误判
                const int tpid = proc64_create64("httpsprobe", 0);
                if (tpid > 0 && proc64_start_elf64(tpid, "/bin/httpsprobe") == 0) {
                    const uint64_t t0 = g_ticks64;
                    int exited = 0;
                    while ((g_ticks64 - t0) < (uint64_t)PIT_HZ_64 * 240u) {   // 有界等待 240 s
                        int st = -1;
                        for (int i = 0; i < PROC64_MAX; i++) {
                            Proc64Info in;
                            if (proc64_info64(i, &in) == 0) continue;
                            if ((int)in.pid == tpid) { st = (int)in.state; tcode = in.exit_code; break; }
                        }
                        if (st == (int)PROC64_EXITED) { exited = 1; trc = (tcode == 0) ? 0 : -1; break; }
                        if (st < 0) break;                                    // 进程没了
                        task_sleep64(2);
                    }
                    if (!exited) { (void)proc64_kill64(tpid, 9); trc = -2; }
                    if (proc64_find64(tpid)) proc64_destroy64(tpid);
                } else {
                    if (tpid > 0 && proc64_find64(tpid)) proc64_destroy64(tpid);
                    trc = -3;
                }
                panic64_watchdog_unpause64();
            } else {
                trc = -4;                            // 共享地址空间模式（UEFI 固件页表）：建不出进程，如实记录
            }
            dbg64_line_begin64();
            dbg64_str("[TLS64] probe done pid-exit rc=");
            dbg64_sdec64(trc);
            dbg64_str(" code=");
            dbg64_sdec64(tcode);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    // ---- v0.12.6: [BROWSER64] 浏览器启动钩子（只在验收夹具盘上触发）----
    // 触发：卷里有 /etc/browser.on（tools/browser_pack_win.py --on 写）。发行镜像没有它 ->
    //   一个进程都不多建、一个像素都不多画（与 /etc/tls_probe.on 同一套夹具约定）。
    // 路径：必须是**真进程**（proc64_create64 + proc64_start_elf64）；app64_run_any64 那条同步单例
    //   装载器在合成器活着时会 [ELF64] reject reason=busy（v0.12.4 的实测血账）。
    // 与 [TLS64] 唯一的区别：**不等待**。浏览器是常驻 GUI 程序，等它退出就等于卡死在
    //   gui64_run 之前；这里 create+start 之后立刻返回，浏览器作为独立进程与桌面一起被调度。
    {
        uint32_t bty = 0, bsz = 0;
        if (vfs64_stat("/etc/browser.on", &bty, &bsz) == 0) {
            int bpid = -1;
            int brc = -1;
            if (proc64_isolate64()) {
                bpid = proc64_create64("browser", 0);
                if (bpid > 0) {
                    brc = proc64_start_elf64(bpid, "/bin/browser");
                }
            } else {
                brc = -4;                 /* 共享地址空间模式（UEFI 固件页表）：建不出进程 */
            }
            dbg64_line_begin64();
            dbg64_str("[BROWSER64] launch flag=/etc/browser.on pid=");
            dbg64_sdec64(bpid);
            dbg64_str(" start_rc=");
            dbg64_sdec64(brc);
            dbg64_str(" wait=0");
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    // ---- USB 主机（UHCI）：枚举 HID 引导键盘（只做引导键盘；EHCI/xHCI 未做）----
    // 位置：net64 之后、gui64_run 之前（那之后不再返回）；找不到主控/没插设备/枚举失败都
    //   只打点并返回负值，系统照常启动、桌面照常工作（自检按 skipped 处理，不算失败）。
    // 运行期轮询由 kusb 内核线程负责（见 kernel/task64.cpp），不占用这里的执行流。
    (void)usb64_init64();
    // ---- ★ xHCI（USB 3.x，kernel/xhci64.cpp）：HID 引导键盘 + USB 存储（只读）----
    // 位置：**usb64_init64() 之后**（两个主控各自独立：先后顺序只决定驱动器号/设备数的排列，
    //   互不干扰；都是"找不到主控/没插设备只打点"的优雅降级）。运行期轮询同样归 kusb 线程
    //   （task64.cpp 不改：usb64_poll64() 里会调 xhci64_poll64()）。
    (void)xhci64_init64();
    // ---- ★ EHCI（USB 2.0，kernel/ehci64.cpp）：USB 存储（BOT/SCSI，★ 可写）----
    // 位置：**xhci64_init64() 之后**（三台主控各自独立：先后顺序只决定驱动器号/设备数的排列，
    //   互不干扰；都是"找不到主控 / 没插设备 / 枚举失败只打点并返回负值"的优雅降级 —— 绝不 PANIC、
    //   绝不改变启动流程）。只接管 **High-speed** 端口；PortOwner=1（伴随 UHCI/OHCI）的端口不抢，
    //   复位后 PED 没起来（FS/LS 设备）的端口写 PortOwner=1 交还伴随控制器。
    //   ★ **HID 键盘在 EHCI 上没做**（中断传输）：键盘由 UHCI/xHCI 覆盖，见 kernel/ehci64.h 顶部。
    // ★ 本轮已完成（原来是"下一步做"的三条，现在都落地了，如实记录）：① EHCI 的存储设备已经**并进
    //   usb64 的存储门面**（usb64_msc_* = UHCI + EHCI 聚合，驱动器号仍落在 24..；见 kernel/usb64.h）；
    //   ② 运行期热插拔轮询已接进 usb64_poll64()（它调 ehci64_poll64()，并做"数量差分 -> 重扫盘符"）；
    //   ③ tests/ehci64_test.py 已写（三场景：纯 EHCI / companion / 反例）。
    (void)ehci64_init64();
    // ---- ★ 批次 O：USB 存储（U 盘）接进来之后**重扫盘符表** ----
    // 为什么必须重扫：drive64_scan64() 上面（vfs64 挂载成功那条路径）已经跑过一次，那时 USB
    //   存储还没枚举（usb64_init64 排在 net64 之后）。重扫会把 U 盘上的 FAT32/VimtuFS2 卷按现有
    //   规则识别 -> 挂载 -> 分配盘符（D:/E:…），容量/可用/只读标记全部由现有代码算出来。
    // ★ 本轮：usb64_msc_count64() 现在是"UHCI + EHCI"的**门面计数**（见 kernel/usb64.h），所以
    //   EHCI 上的 U 盘自然也被这一小段算进来 —— 打点里 uhci/ehci/xhci 分开报，排障时能看出盘挂在哪。
    // 幂等性：drive64_scan64() 对同一块盘/同一个卷复用已有的 vfs64 槽与 fs64 卷号（见其注释），
    //   所以重扫不会动 C: 的盘符、也不会把卷表撑爆；**没插 U 盘时整段跳过**（行为与改动前一致）。
    if (usb64_msc_count64() > 0 || xhci64_msc_count64() > 0) {
        const int u = usb64_msc_uhci_count64();          // 只数 UHCI 那一段（门面计数 == uhci + ehci）
        const int e = usb64_msc_count64() - u;           // EHCI 那一段
        const int x = xhci64_msc_count64();
        dbg64_line_begin64();
        dbg64_str("[USBST] storage attached -> rescan drive letters (usb drives=");
        dbg64_dec((uint64_t)(u + e + x));
        dbg64_str(", uhci=");
        dbg64_dec((uint64_t)u);
        dbg64_str(" ehci=");
        dbg64_dec((uint64_t)e);
        dbg64_str(" xhci=");
        dbg64_dec((uint64_t)x);
        dbg64_str(")\n");
        dbg64_line_end64();
        (void)drive64_scan64();
        drive64_dump64();
        (void)drive64_selftest64();
    }
    // 运行期轮询由 kusb 内核线程负责（见 kernel/task64.cpp），不占用这里的执行流。
    // （上面那行 usb64_init64() 的注释见下：找不到主控/没插设备只打点，系统照常启动。）
    // ---- Intel HDA 声卡（kernel/hda64.cpp）：初始化 + 一次可验证的输出证据 ----
    // 位置：usb 之后、gui64_run 之前（那之后不再返回）；没声卡只打一行 [HDA64] not found，
    //   面板/设置页按 hda64_ready64() 如实降级（driver absent；内存态），系统照常启动。
    // 自检会送一段已知 PCM（120ms 1kHz 方波）并断言控制器侧 LPIB/BCIS 前进（[HDA64] selftest PASS）。
    hda64_init64();
    (void)hda64_selftest64();
    con64_live_pump64();          // ★ v0.9.2 实时泵：声卡/输入这一段的日志
    // ---- 批次 A 后半：update 标记检查 + preload 预热（都在进桌面之前）----
    // 顺序：update 先查（有 pending 会应用 -> store/ring log -> /update.done -> 自动软重启，不返回）；
    //       没有 pending 就照常往下走，然后 preload 预热字形/图标（打点带 rdtsc64 实测证据）。
#ifndef VIMTU_INSTALLER_MEDIA
    // ---- ★ 本批（预算）：中文面外置的**第二装载点**（vfs/store 都已经起来）+ 如实收尾 ----
    // 为什么要有第二个点：第一点在 ata64_init64() 之后，那时盘符扫描还没做
    //   （demo64 的原始区读取优先用"系统盘"，判不出来才退回 drive 0）——引导盘不是 PATA-0 的档
    //   在第一点会失败，这里重试一次（幂等：已经就绪就直接返回 0）。
    // 两个点都没成 -> font_external_give_up64()：中文面缺席（缺字占位），
    //   [FONT64] faces=… cjk=0 + cjk_ext_na=1 —— **不是失败**，系统照常进桌面。
    // 位置必须在 preload64_run64() 之前：字形预光栅化要按"中文面在不在"来决定预热什么。
    if (font_external_load64() != 0) font_external_give_up64();
    // ★ v0.4.8：最小 fontconfig —— 读 /etc/fonts.conf（缺了就幂等种一份默认），
    //   把"笔画加厚 / UI 抗锯齿开关"落到字体层。位置：中文面就绪之后、preload 预热之前
    //   （预热要按最终的字形位图来做）。卷不可写时 seed 失败也**只打点**，绝不影响启动。
    (void)fontcfg64_init64();
#endif
    (void)update64_check64();
    (void)preload64_run64();
    con64_live_pump64();          // ★ v0.9.2 实时泵：用户态/设备这一段的日志
    // ★ v0.7.1（P2）：桌面路径也跑一次 FD 层自检。
    //   为什么：它之前只在安装介质那条启动路径调（kernel64.cpp:1203 的分支），
    //   于是"装好的盘"上 poll/select 的 fd 就绪判断没有任何运行时证据。
    (void)fd64_selftest64();
#ifndef VIMTU_INSTALLER_MEDIA
    // ==================== ★ v0.9.33：ring3 驱动框架（混合驱动架构的第一次真正落地）====================
    // 顺序要点：
    //   1) r3drv64_init64()：分配"拷贝对照"暂存页 + 读 /etc/r3drv.conf + 打 [R3DRV] init；
    //      **必须在系统卷挂载之后**（配置文件在卷里），也必须在 store/config 之后（口径一致）。
    //   2) r3drv64_autostart64()：按"分区上的文件系统类型"找目标卷（这里找 ext4），
    //      把 /usr/bin/ext4svc 作为**独立 ring3 进程**拉起；没有目标卷就只打一行 skipped。
    //      —— 这一点很关键：**绝大多数回归夹具里没有 ext4 卷**，所以它们的行为一个字节不变。
    //   服务注册/心跳/零拷贝都在调度器上线之后异步发生；监督器在 kheart 线程里每秒推进一次
    //   （见 kernel/task64.cpp 的 kheart_entry），所以本函数**不等待**服务就绪。
    r3drv64_init64();
    (void)r3drv64_autostart64();
    // ★ v0.9.40：内核 -> ring3 服务的**反向 RPC** 自检（/etc/r3drv.conf 的 rpc=1 才跑）。
    //   默认关，所以既有夹具行为一个字节不变；它证明"内核能通过服务列 ext4 目录、读文件"。
    ext4vol64_boot64();
    con64_live_pump64();
#endif  // VIMTU_INSTALLER_MEDIA
    // ---- UEFI 运行期 CR3 实验（编译期开关，默认关；见 docs/UEFI地址空间实验报告.md）----
    // 位置：gui64_run 之前建一个**延迟 5 秒**的内核任务 —— 它跑的时候 [GUI64] ready 已经打出来了，
    //   所以即使 VMware EFI 下 mov cr3 真的触发复位，"桌面起来了"这条证据也已经留在串口里。
    // 默认构建（没有 -DPROC64_UEFI_CR3_EXPERIMENT=1）这两行不编进去，行为与之前完全一致。
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
    (void)proc64_uefi_cr3_experiment_start64();
#endif
    // ==================== Rust 模块自检（项目路线：C + C++ + Rust）====================
    // 位置：所有启动期工作之后、开机滚屏之前 —— 这样 [RUST64] 行会进 boot console 的
    //   回放缓冲（屏上也能看到），并且**在进桌面之前**就证明"Rust 真的在跑"。
    rust64_boot_init64();
    con64_live_pump64();          // ★ v0.9.2 实时泵：Rust 模块这一段的日志
    // ==================== 开机滚屏引导控制台（批次 N）====================
    // 位置：所有启动期工作之后、gui64_run 之前 —— 也就是"进桌面之前"屏上跑一遍这次启动真的
    //   跑出来的内核日志（回放缓冲 + 实时追加），停 CON64_STAY_MS 或按任意键，然后进桌面。
    // 开关：config64 的 boot.verbose（默认 1；终端 `boot verbose on|off` 持久化到 store64）。
    //   关掉时只打 [CON64] verbose=0 skipped，缓冲/dmesg 照常。
    // ★ v0.9.2：控制台的第三段（收尾）—— 补画残留 + 打 follow/live/skip 证据行 + 冻结画面。
    //   挂接早在 os_boot_path 开头就做完了（见上面 con64_boot_screen64 的调用点）。
    con64_boot_screen_done64();
    // ★ v0.11.8：进图形阶段之前再把 CR0.WP 补一次（启动期有路径会临时清掉，实测见 [ISO64] wp leak）
    // ★ v0.12.0：这里原来调 iso64_reassert64() 兜底 —— 那等于把"有没有泄漏"这个判据自己抹掉。
    //   改成**只查不补**的现场检查：判据是三次启动都出现 wp=1，且**没有** `wp leak detected` 行。
    (void)iso64_check_wp64("gui-entry");
    gui64_run(bi);          // 不返回：进入桌面消息循环
}
#endif

extern "C" [[noreturn]] void kmain64(void* arg0, void* arg1) {
    (void)arg0; (void)arg1;

    // 1) 串口先就绪，保证后面每条日志都能看到
    dbg64_serial_init();
    // 1b) 开机滚屏引导控制台：**从第一条日志起**就镜像进环形缓冲（这台机器/这次启动的完整启动日志）。
    //     位置讲究：必须在 bss_clear_64() **之前** —— 缓冲本体在 .data（section(".data.con64")），
    //     清 .bss 不会碰它；而 dbg64 的 sink 指针在 .bss，所以清完还要 con64_rehook64() 重挂。
    con64_init64();

    // 2) 确认我们真的在 64 位长模式下（读 IA32_EFER，LMA 位必须为 1）
    uint32_t efer_lo, efer_hi;
    __asm__ volatile("rdmsr" : "=a"(efer_lo), "=d"(efer_hi) : "c"(0xC0000080));
    dbg64_str("[LM64] ENTERED LONG MODE efer=");
    dbg64_hex64(((uint64_t)efer_hi << 32) | efer_lo);
    dbg64_nl();
    if (!(efer_lo & (1u << 10))) {   // EFER.LMA
        halt_forever("EFER.LMA not set (not in long mode)");
    }

    // 3) 清 .bss（CPU 复位不清 RAM，硬重启后必须自己清）
    dbg64_str("[LM64] bss ");
    dbg64_hex64((uint64_t)(uintptr_t)__bss_start);
    dbg64_str("..");
    dbg64_hex64((uint64_t)(uintptr_t)__bss_end);
    dbg64_nl();
    bss_clear_64();
    con64_rehook64();       // ★ 清 .bss 把 sink 指针清零了：重新挂上（缓冲内容还在，见 console64.h 顶部说明）
    dbg64_str("[LM64] BSS CLEARED");
    dbg64_nl();

    // 4) 读 BootInfo（loader 写在 0x1000）
    BootInfo* bi = (BootInfo*)(uintptr_t)BOOT_INFO_ADDR;
    if (bi->magic != BOOT_INFO_MAGIC) {
        dbg64_str("[LM64] BOOTINFO BAD magic=");
        dbg64_hex64(bi->magic);
        dbg64_nl();
        halt_forever("bad bootinfo magic");
    }
    dbg64_str("[LM64] BOOTINFO OK magic=");
    dbg64_hex64(bi->magic);
    dbg64_nl();

    // 5) 图形模式参数（M1 的 fb 模块要靠它建帧缓冲）
    dbg64_str("[LM64] LFB addr=");
    // ★ v0.9.8：打印**完整 64 位**帧缓冲物理地址（低 32 位在老字段、高 32 位在新增的 lfb_addr_hi）。
    //   UEFI GOP 在大显存卡上会把帧缓冲放到 4GiB 以上，只打低 32 位会看到一个假地址。
    dbg64_hex64((uint64_t)bi->lfb_addr | ((uint64_t)bi->lfb_addr_hi << 32));
    dbg64_str(" size=");
    dbg64_dec(bi->width); dbg64_str("x"); dbg64_dec(bi->height);
    dbg64_str(" bpp="); dbg64_dec(bi->bpp);
    dbg64_str(" pitch="); dbg64_dec(bi->pitch);
    dbg64_str(" mode=0x"); dbg64_hex64(bi->mode_num);
    dbg64_str(" modes="); dbg64_dec(bi->mode_count);
    dbg64_str(" edid="); dbg64_dec(bi->edid_ok);
    dbg64_nl();

    // 6) 内存地图
    dump_e820(bi);


    // 6b) 64 位内存管理：页池 + 内核堆。
    //     位置讲究：必须在 E820 之后（页池上界来自 E820）、在任何 kmalloc_64 之前。
    //     布局避让三处固定占用（内核 .bss 到 ~36.4MB、安装载荷 64~68MB、内核栈 0x7C000），
    //     详见 kernel/mem64.cpp 顶部注释。自检失败会打印失败掩码，供自动验收定位。
    mem_init_64(bi);
    {
        const int mst = mem_selftest_64();
        if (mst != 0) {
            dbg64_str("[MEM64] selftest FAILED mask=");
            dbg64_dec((uint64_t)mst);
            dbg64_nl();
        }
    }
    // 6c-0) 硬件清单 / ACPI 平台表 / 文件系统自检（两份内核都跑得到）：
    //   hwinfo64：CPUID + PCI 枚举，只往 0xCF8/0xCFC 读设备配置，不写任何设备寄存器；
    //   acpi64  ：只读固件放好的 RSDP/RSDT/XSDT 表，不切 ACPI 模式、不接管中断；
    //   vfs64   ：自检在 64 扇区内**内存假盘**上跑（格式化/写/读/删），对真盘只做只读探测，不写盘。
    //   edid64  ：只读引导层已经读进 0x7600 的 EDID（BootInfo.edid_ok 说了算），
    //             不碰 fb 状态、不写 0x3DA/CRTC —— 设置页/任务管理器的刷新率来自这里。
    //             ★ 两份内核都跑（安装介质也打这两行日志，便于同一份验收脚本核对）。
    hwinfo_init64();  (void)hwinfo_selftest64();
    acpi_init64();    (void)acpi_selftest64();
    (void)edid64_selftest64();   // 解析已在 display64_init64 之前做过（幂等；这里只跑自检、不重复打点）   // 只读：EDID 解析 + 自检（合成样本离线自证）
    // ★ v0.9.24：/sys 合成节点树自检（stat/read/list 全走 fs64 的同一批入口；打 [SYSFS64] 行）
    (void)sysfs64_selftest64();
    (void)vfs64_selftest64();
    // 6c) 任务系统：把当前执行流登记为任务 0（内核主流程 -> 最终进入桌面消息循环）。
    //     必须在 mem_init_64 之后（任务栈来自内核堆），且在进入桌面之前。
    //     ★ 安装程序内核不链接 task64.cpp，所以整段用宏包起来。
#ifndef VIMTU_INSTALLER_MEDIA
    task_init64();
#endif

    // 7) 64 位能力自检：指针宽度、RIP 相对寻址、CR3 可读
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    dbg64_str("[LM64] ptr_bits=");
    dbg64_dec(sizeof(void*) * 8);
    dbg64_str(" cr3=");
    dbg64_hex64(cr3);
    dbg64_str(" cr4=");
    {
        uint64_t cr4; __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        dbg64_hex64(cr4);
    }
    dbg64_nl();

    // 8) 内核镜像规模（用于核对 loader 的 KERNEL_SECTORS 是否够）
    // ★ 用**虚拟**基址算镜像大小：内核已搬高半区（链接在 0xFFFFFFFF80000000），
    //   而 __bss_end 是高半区地址；用物理基址 ML64_KERNEL_BASE 会得到天文数字。
    uint64_t kb = ((uint64_t)(uintptr_t)__bss_end - ML64_KERNEL_VA_BASE + 1023) / 1024;
    dbg64_str("[LM64] kernel_image_kb=");
    dbg64_dec(kb);
    dbg64_str(" limit_kb=");
    dbg64_dec(ML64_KERNEL_MAX_BYTES / 1024);
    dbg64_nl();


    // 9) 平台层：PIC 重映射 + TSS + IDT + PIT，开中断实测时钟
    //    这是 M1 的第一块地基 —— 中断不走通，后面的任务系统/GUI 都无从谈起。
    dbg64_str("[LM64] x86_init64 ...");
    dbg64_nl();
    x86_init64();
    __asm__ volatile("sti");            // 开中断（IDT 已就绪）

    dbg64_str("[LM64] pre-sti rsp=");
    dbg64_hex64(read_rsp64());
    dbg64_str(" cs=");
    dbg64_hex64(read_cs64());
    dbg64_str(" ticks0=");
    dbg64_dec((uint64_t)g_ticks64);
    dbg64_nl();

    // 用 hlt 等 12 个 tick（约 48ms）：能等到就说明 PIT 中断真的进来了。
    // 带一个防死循环计数器：中断没到就打印 TIMEOUT 而不是永远卡住（便于自动验收定位）。
    uint64_t t0 = g_ticks64;
    uint64_t loop_guard = 0;
    while (g_ticks64 < t0 + 12) {
        if (++loop_guard > 2000000000ULL) {
            dbg64_str("[LM64] PIT IRQ TIMEOUT ticks=");
            dbg64_dec((uint64_t)g_ticks64);
            dbg64_str(" guard=");
            dbg64_dec(loop_guard);
            dbg64_nl();
            break;
        }
        __asm__ volatile("hlt");
    }
    uint64_t t1 = g_ticks64;
    dbg64_str("[LM64] PIT IRQ OK ticks=");
    dbg64_dec(t1 - t0);
    dbg64_str(" irq_total=");
    dbg64_dec(g_irq_total64);
    dbg64_str(" rtc=");
    {
        int hh = 0, mm = 0, ss = 0;
        rtc_get_time64(&hh, &mm, &ss);
        dbg64_dec(hh); dbg64_str(":"); dbg64_dec(mm); dbg64_str(":"); dbg64_dec(ss);
    }
    dbg64_nl();
    dbg64_str("[LM64] M0 PASS");
    dbg64_nl();

    // ==================== 图形栈 + 输入（安装程序的前置条件）====================
    // 安装程序只需要 framebuffer + TrueType 字体 + 键鼠三样；完整的桌面 GUI
    // （gui.cpp / task.cpp / mem.cpp）等 M1 收尾时再接，避免一次引入太多变量。
    fb_init(bi);
    dbg64_str("[G64] fb render=");
    dbg64_dec((uint64_t)fb_width()); dbg64_str("x"); dbg64_dec((uint64_t)fb_height());
    dbg64_str(" phys=");
    dbg64_dec((uint64_t)fb_phys_width()); dbg64_str("x"); dbg64_dec((uint64_t)fb_phys_height());
    dbg64_str(" zoom="); dbg64_dec((uint64_t)fb_get_zoom());
    dbg64_nl();
    // ★ 驱动线 3：virtio-gpu（2D）显示后端 —— 把"整屏/区域 blit"从 CPU 逐像素搬到设备。
    //   位置讲究：**必须在 fb_init 之后**（要 LFB/后备缓冲的几何与物理页），且在 font_init/桌面之前
    //   （自检的三段要在屏幕上还没有别的内容时抓帧）。没有 virtio-gpu 时 init 只打一行
    //   "[VGPU] not found"、selftest 打一行 skipped、bench 直接返回 —— 软件路径一个字节都不变。
    //   有设备时：init 建 resource + 绑后备缓冲物理页（先不设 scanout），selftest 三段
    //   （软件路径截图 / 设 scanout + 同一图案走设备 / 只改请求区域）各保持 2.5s 供验收抓帧，
    //   （软件路径截图 / 设 scanout + 同一图案走设备 / 只改请求区域）各保持 2.5s 供验收抓帧，
    //   随后 bench 打设备 vs 软件的 rdtsc 中位数（见 [VGPU] bench 行）。
    // ★ v0.9.4（通用 GPU 层 P1）：在 fb_init 之后、vgpu64_init64 之前枚举显示类设备。
    //   位置讲究：本层探 BAR 窗口时会临时改设备的地址译码（几微秒），此时桌面还没画、
    //   引导控制台也还在早期 —— 风险最小。它只读身份寄存器 + 打 [GPU] 报告，不接管 scanout。
    gpu64_init64();
    vgpu64_init64();
    // ★ v0.9.2：默认**静默**接管显示（只设 scanout，一个测试像素都不画）。
    //   三段图案自检（一整屏 LCG 彩色图案 + 三段各保持 2.5~3s）和 bench（连翻整屏）改成
    //   opt-in —— 它们正是用户报的"开机先闪一下彩色撕裂测试图"。
    if (boot_probe64()) {
        (void)vgpu64_selftest64();
        (void)vgpu64_bench64();
    } else if (!vgpu64_enable_quiet64()) {
        dbg64_line_begin64();
        dbg64_str("[VGPU] scanout quiet skipped (device not ready / geom mismatch; soft LFB path stays)");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ★ v0.5.5：硬件光标平面（fw_cfg `cursor=1` 才开；缺省走软件光标，既有像素行为不变）。
    //   放在 bench 之后：此时 scanout 已经设好、几何也已确认，光标位图才可能被设备真正扫描出去。
    (void)fb_cursor_run64();
    // ★ v0.9.12：DRM/KMS + evdev 内核门面（ring3 通过 /dev/dri/card0、/dev/input/event* 用它）。
    //   位置的三个理由：
    //     1) **必须在 fb_init 之后**：模式枚举/呈现要用 fb 的既有几何与后备缓冲物理页；
    //     2) **必须在 vgpu64_init64 + 上面那段 scanout 设置之后**：混合呈现要在"有设备/没设备"
    //        已成定局时才判定 path=gpu|path=cpu（判定结果就是 vgpu64_blit64 的返回值，不猜）；
    //     3) **必须在 font_init/桌面之前**：自检会翻一帧测试图案然后再把开机画面翻回来
    //        （[DRM] selftest / [DRM] present 两行留在串口里），此时屏上还没有别的内容。
    //   自检失败**不算**启动失败：只在串口留 [DRM] selftest FAIL reason=... 一行，系统照常起。
    drm64_init64();
    (void)drm64_selftest64();

    font_init();
    dbg64_str("[G64] font faces=");
    dbg64_dec((uint64_t)font_face_count());
    dbg64_str(" line_h=");
    dbg64_dec((uint64_t)font_line_height());
    dbg64_nl();
    font_selftest();     // 四个字体面：加载状态 / 中英 1:2 / 查询链 / 兜底命中 —— [FONT64] 打点（验收脚本按行断言）

    // ★ 踩坑记录（M2：安装程序按键全乱："回车"变成 Esc）：
    //   这段初始化曾经被复制成两份。第二次 kbd_init() 读 8042 命令字节时，
    //   缓冲里还留着 mouse_init() 发 F6/F4 得到的 ACK(0xFA)，于是命令字节被
    //   当成 0xFA|0x01 = 0xFB 写回去：bit6（扫描码集 2 -> 集 1 翻译）被清掉，
    //   键盘从此送来集 2 码，而解码表是集 1 -> 按键全乱。
    //   现在只初始化一次，且 input.cpp 里读写命令字节都会先排空缓冲 + 强制 bit6=1。
    kbd_init();
    mouse_init();
    pic_unmask64(1);                 // IRQ1：键盘
    pic_unmask64(12);                // IRQ12：鼠标（自动级联开放 IRQ2）
    dbg64_str("[G64] input ready (kbd irq1 + mouse irq12)");
    dbg64_nl();

    // ==================== 屏幕硬件检查报告（真机可用性套件 item 5a）====================
    // 为什么放在这里：图形 + 字体 + 键鼠都已经就绪（fb_init/font_init/kbd_init/mouse_init 在上面），
    // 而安装程序/桌面还没开始跑 —— 真机上没有串口，这是用户唯一能在"还没进系统"时看到的诊断画面。
    // 位置的三点理由：
    //   1) 必须在输入就绪之后（任意键跳过要能收到键；kbd_drain 会清掉进页前的按键）；
    //   2) 必须在 setup64_run()/os_boot_path() 之前（那之后不再返回）；
    //   3) 报告内部会确保 ahci64_init64()/display64_init64() 已跑（都是幂等只读探测），
    //      这样"存储/显示"区块在安装程序枚举磁盘之前就有真值。
    // 展示时长 5 秒（规格要求"约 5 秒"），任意键提前结束；打点见 hwui64_show64。
    (void)hwui64_selftest64();
#ifdef VIMTU_INSTALLER_MEDIA
    // 安装介质：四份字体**内嵌**，就地画（向导在卷成型之前就要画中文）
    (void)hwui64_show64(5000);
#else
    // ★ 修「冷启动 5 秒缺字屏」：已安装系统**不在这里画报告页**。
    //   原因：中文面（face 1）是**外置**的，两个装载点都在 os_boot_path() 里（1015 / 1323），
    //   而本行在 os_boot_path() **之前** —— 画的那一刻 face 1 必然没就绪，报告页里的汉字全走
    //   font_draw_missing_box() 的 1px 空心方框（这就是那 5 秒"缺字屏"；仓库在 font.h:52 把
    //   它记成"如实边界"，本批真的修掉）。
    //   现在改到 os_boot_path() 里、**中文面装载点 + display64 初始化之后**再画（见那里一行）。
    //   5 秒、任意键跳过、[HWUI] report shown 打点语义一个字不变；报告内容仍由本行的
    //   hwui64_selftest64() 构建（所以 [HWUI] report lines= 的位置也不变）。
#endif

#ifdef VIMTU_INSTALLER_MEDIA
    // 安装介质**不显示开机滚屏引导控制台**（有意为之）：
    //   向导一开机就在等按键，滚屏会吞掉注入/按下的按键 —— 实测会让 install_flow / esp_install
    //   这类"回车×N 进向导"的脚本失败。滚屏只用于"进入已安装系统"那条路径（见 os_boot_path()）；
    //   启动日志本体照旧进环形缓冲，装好后终端 `dmesg` 仍可看。
    // ==================== 安装介质：进入安装程序（不返回）====================
    // 流程：语言 → 现在安装 → 许可 → 安装类型 → 磁盘与分区 → 安装进度 → 完成/自动重启。
    dbg64_str("[G64] entering setup wizard");
    dbg64_nl();
    setup64_run(bi);
#else
    // ==================== 已安装的系统：系统启动路径 ====================
    // 走到这里说明运行的不是安装介质，而是装到硬盘上的系统（安装程序写进硬盘的
    // 那份内核不带 VIMTU_INSTALLER_MEDIA 宏）。
    os_boot_path(bi);
#endif
}

// ==================== ★ v0.5.7：ELF 装载分块之间的让出点 ====================
// kernel/elf64.cpp 里 `e64_read_at64()` 每读 4 KiB 就调一次这个钩子（那边是**弱符号**，默认空）。
// 为什么必须有：内核任务之间**非抢占** —— appload 任务装载 /bin/browser（60 KB）实测 5.6 秒，
//   期间如果一次都不让出，GUI 帧（任务 0）就画不了、也喂不了看门狗，
//   `[WD64] watchdog fire stale=5200ms timeout=5000ms` 直接把系统打成蓝屏
//   （这正是用户报的"点浏览器/办公套件不弹窗、没有界面"）。
// 为什么判断 IF：不能在关中断/中断上下文里 yield（会睡死）。只有可抢占时才真让一个 tick。
#ifndef VIMTU_INSTALLER_MEDIA
void elf64_yield64() {
    uint64_t fl = 0;
    __asm__ volatile("pushfq; popq %0" : "=r"(fl));
    if (fl & 0x200ULL) task_yield64();
}
#else
// 安装程序内核没有调度器（不链 kernel/task64.cpp）：保持弱符号的空行为即可 ——
// 安装向导是单线程同步流程，装载时本来就没人需要被让出。
void elf64_yield64() { }
#endif
