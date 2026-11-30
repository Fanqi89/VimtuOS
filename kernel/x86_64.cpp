// x86_64.cpp - Vimtu64 平台层实现（64 位长模式：PIC / PIT / IDT / TSS / RTC）
//
// 与 32 位 kernel/x86.cpp 的关系：这是 64 位版本，接口见 x86_64.h。
//   32 位构建用 x86.cpp，64 位构建用本文件，互不影响。
//
// 关键差异（64 位专有）：
//   * IDT 门是 16 字节、偏移拆成 low/mid/high 三段，基址 64 位；
//   * GDTR/IDTR 的基址是 64 位；
//   * 必须建立 TSS 并 ltr：Intel SDM 要求长模式下 IDT 里存在中断/陷阱门时 TR 有效；
//   * 中断帧由 isr_stubs64.asm 定义（见那里的权威注释），本文件按 pt_regs64 解释；
//   * 长模式下 PUSH/POP Sreg 受限（PUSH 全禁、POP 只允许 fs/gs），所以帧里的
//     段寄存器槽是占位值，内核里这些选择子恒为 0x10。
#include "x86_64.h"
#include "debug64.h"
#include "kpti64.h"      // ★ v0.11.9：KPTI（门重定向 / 共享入口栈 / TSS.rsp0 语义）
#include "iso64.h"       // ★ v0.12.0：SMAP（进内核 CLAC / 违规处置）与 WP 现状

// ==================== 全局状态 ====================
volatile uint64_t g_ticks64 = 0;
volatile uint64_t g_irq_total64 = 0;
// 中断路由模式（见 x86_64.h）：0 = 8259 PIC，1 = LAPIC+IOAPIC（kernel/apic64.cpp 置位）。
// 定义放在平台层，EOI / pic_unmask64 两条路径都在这里分派。
volatile uint32_t g_irq_mode64 = 0;

static uint32_t g_syscall_count = 0;
static uint32_t g_page_fault_count = 0;

// ==================== 描述符与寄存器结构 ====================
struct GDTEntry64 {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  gran;
    uint8_t  base_high;
} __attribute__((packed));

struct TSSEntry64 {                  // 64 位 TSS 描述符占两个普通槽（16 字节）
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  gran;
    uint8_t  base_high;
    uint32_t base_upper;
    uint32_t reserved;
} __attribute__((packed));

struct GDTR64 { uint16_t limit; uint64_t base; } __attribute__((packed));
struct IDTR64 { uint16_t limit; uint64_t base; } __attribute__((packed));

struct IDTEntry64 {
    uint16_t off_low;
    uint16_t selector;
    uint8_t  ist;            // bit0..2 = IST 索引，其余保留
    uint8_t  type_attr;      // P(bit7) | DPL(bit6..5) | 0 | 门类型(0xE 中断门 / 0xF 陷阱门)
    uint16_t off_mid;
    uint32_t off_high;
    uint32_t zero;
} __attribute__((packed));

struct TSS64 {               // 104 字节；本系统只用 rsp0
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

static IDTEntry64 g_idt[256];
static IDTR64     g_idtr;
static TSS64      g_tss;
static GDTR64     g_gdtr;
// ★ v0.11.9（KPTI）：这两张表可能被搬到共享入口区（见 x86_64_kpti_enable64）。
//   之后所有写/读都必须走这两个指针 —— 直接写 g_idt / g_tss 会改到"已经不再生效的副本"。
static IDTEntry64* g_idtp       = g_idt;
static TSS64*      g_tss_active = &g_tss;
// ==================== GDT 布局（8 项；顺序是硬约束，别乱排）====================
//   index  选择子  DPL  描述
//     0    ----     0    null
//     1    0x08     0    内核代码（64 位，L=1）
//     2    0x10     0    内核数据
//     3    (0x18)   0    保留（历史 TSS 槽；现在必须空出来）
//     4    0x23     3    用户数据
//     5    0x2B     3    用户代码（64 位，L=1）
//     6..7 0x30     0    TSS（64 位 TSS 描述符占 2 个 8 字节槽）
//
// ★ 为什么必须是这个顺序：今后要上长模式 syscall/sysret 时，SYSRET 用
//   STAR[63:48]（标准值 0x1B）自动算出用户选择子：CS = STAR[63:48]+16 = 0x2B、
//   SS = STAR[63:48]+8 = 0x23；SYSCALL 用 STAR[47:32]/[31:16] 得内核 CS/SS
//   （0x08/0x10）。也就是说 用户 SS 必须落在 index 4、用户 CS 必须落在 index 5，
//   内核 CS/DS 必须留在 index 1/2 —— TSS 只能退到 index 6/7。
//   把用户段排到别的下标会让 sysret 落到错误的选择子（表现为回到用户态即 #GP），
//   而改下标必须同时改 STAR；这里一次排到位，避免以后再搬。
//
// ★ 改动后必须确认既有选择子不变：内核 CS=0x08、内核 DS=0x10（IDT/中断桩/
//   task64 的帧构造/entry64.asm 的段加载都写死了这两个值）。
static GDTEntry64 g_gdt[8];

// ==================== 中断机制探针（诊断专用）====================
// 只有 build64.sh 传 -DVIMTU_PROBE_INT 时才编译。用途：把"IDT/门/桩"与"PIC/PIT 投递"
// 分开验证 —— 探针桩在栈顶压一个标记，再把 rsp 交给这里，帧里只有 CPU 自己的字段。


// ==================== IDT ====================
void idt_set_gate64(uint8_t num, uint64_t base, uint16_t sel, uint8_t flags, uint8_t ist) {
    // ★ v0.11.9（KPTI）：这座门以后可能在 ring3 里被用到，那样的门必须指向**共享入口区**
    //   里的蹦床 —— 用户地址空间里没有内核高半区，指到 isrN_64 就是取指 #PF。
    //   没启用 KPTI 时 kpti64_tramp64() 恒返回 0，这里的 base 原样保留（行为不变）。
    if (base) {
        const uint64_t t = kpti64_tramp64((int)num);
        if (t) base = t;
    }
    g_idtp[num].off_low   = (uint16_t)(base & 0xFFFF);
    g_idtp[num].selector  = sel;
    g_idtp[num].ist       = (uint8_t)(ist & 0x07);
    g_idtp[num].type_attr = flags;
    g_idtp[num].off_mid   = (uint16_t)((base >> 16) & 0xFFFF);
    g_idtp[num].off_high  = (uint32_t)((base >> 32) & 0xFFFFFFFF);
    g_idtp[num].zero      = 0;
}

// 中断桩入口表：isr0_64..isr47_64 + isr128_64（int 0x80）
typedef void (*isr_fn)();
static const isr_fn kIsrTable[49] = {
    isr0_64,  isr1_64,  isr2_64,  isr3_64,  isr4_64,  isr5_64,  isr6_64,  isr7_64,
    isr8_64,  isr9_64,  isr10_64, isr11_64, isr12_64, isr13_64, isr14_64, isr15_64,
    isr16_64, isr17_64, isr18_64, isr19_64, isr20_64, isr21_64, isr22_64, isr23_64,
    isr24_64, isr25_64, isr26_64, isr27_64, isr28_64, isr29_64, isr30_64, isr31_64,
    isr32_64, isr33_64, isr34_64, isr35_64, isr36_64, isr37_64, isr38_64, isr39_64,
    isr40_64, isr41_64, isr42_64, isr43_64, isr44_64, isr45_64, isr46_64, isr47_64,
    isr128_64,
};

static void idt_build() {
    for (int i = 0; i < 49; i++) {
        const uint8_t idx = (i < 48) ? (uint8_t)i : (uint8_t)128;
        // 0x8E = P=1 DPL=0 中断门(0xE)；int 0x80 用 0xEE 允许 DPL=3
        const uint8_t flags = (i == 48) ? 0xEE : 0x8E;
        idt_set_gate64(idx, (uint64_t)(uintptr_t)kIsrTable[i], 0x08, flags, 0);
    }
    // 其余向量保持"未安装"（offset=0、P=0），一旦触发就会 #GP —— 这正是我们想要的
    for (int n = 0; n < 256; n++) {
        if (n < 48 || n == 128) continue;
        idt_set_gate64((uint8_t)n, 0, 0x08, 0x8E, 0);
        g_idtp[n].type_attr = 0x0E;      // 清 P 位：未安装
    }
}

// ==================== TSS ====================
static void tss_write_descriptor() {
    const uint64_t base = (uint64_t)(uintptr_t)&g_tss;
    const uint32_t limit = sizeof(TSS64) - 1;
    // ★ TSS 描述符装在 index 6（+7 作为高 8 字节），因为 index 4/5 被用户 DS/CS 占了
    //   （顺序约束见文件里 g_gdt 上方的说明）。选择子 = 6<<3 = 0x30。
    g_gdt[6].limit_low = (uint16_t)(limit & 0xFFFF);
    g_gdt[6].base_low  = (uint16_t)(base & 0xFFFF);
    g_gdt[6].base_mid  = (uint8_t)((base >> 16) & 0xFF);
    g_gdt[6].access    = 0x89;                                   // P=1 DPL=0 类型 0x9（64 位可用 TSS）
    g_gdt[6].gran      = (uint8_t)((limit >> 16) & 0x0F);        // 无粒度、非 32 位
    g_gdt[6].base_high = (uint8_t)((base >> 24) & 0xFF);
    TSSEntry64* hi = (TSSEntry64*)&g_gdt[6];                     // 覆盖 g_gdt[6] 与 g_gdt[7]
    hi->base_upper = (uint32_t)(base >> 32);
    hi->reserved   = 0;
}

void tss_set_rsp0(uint64_t rsp0) {
    // ★ v0.11.9（KPTI）：KPTI 模式下 TSS.rsp0 **恒为共享入口栈顶** —— 那是 ring3 → ring0
    //   唯一能落脚的栈（用户表里没有内核高半区）。真实内核栈顶只"镜像"给入口蹦床，
    //   帧搬过去之后再当栈用（见 kernel/kpti_blob64.asm 的 kpti64_user_entry64）。
    if (kpti64_on64()) {
        g_tss_active->rsp0 = kpti64_entry_rsp064();
        kpti64_set_kstack64(rsp0);
        return;
    }
    g_tss_active->rsp0 = rsp0;
}

static void tss_init(uint64_t rsp0) {
    uint8_t* p = (uint8_t*)&g_tss;
    for (uint32_t i = 0; i < sizeof(TSS64); i++) p[i] = 0;

    // ---- GDT 8 项（顺序是硬约束：见 g_gdt 上方说明；内核选择子 0x08/0x10 不许变）----
    g_gdt[0] = GDTEntry64{0, 0, 0, 0, 0, 0};                          // null
    g_gdt[1] = GDTEntry64{0xFFFF, 0x0000, 0x00, 0x9A, 0x20, 0x00};    // 0x08 内核 64 位代码
    g_gdt[2] = GDTEntry64{0xFFFF, 0x0000, 0x00, 0x92, 0x00, 0x00};    // 0x10 内核数据
    g_gdt[3] = GDTEntry64{0, 0, 0, 0, 0, 0};                          // 3：保留（index 4/5 让给用户段）
    // 用户段：access = 内核项的 access | DPL(0x60)。代码段带 L=1（gran bit5），数据段不带。
    g_gdt[4] = GDTEntry64{0xFFFF, 0x0000, 0x00, 0xF2, 0x00, 0x00};    // 0x23 用户数据 DPL=3
    g_gdt[5] = GDTEntry64{0xFFFF, 0x0000, 0x00, 0xFA, 0x20, 0x00};    // 0x2B 用户 64 位代码 DPL=3
    // g_gdt[6..7] 由 tss_write_descriptor() 填（TSS 描述符 = 2 个槽）

    g_tss.rsp0 = rsp0;
    g_tss.iomap_base = sizeof(TSS64);        // 指向 TSS 末尾 -> 无 I/O 位图
    tss_write_descriptor();

    g_gdtr.limit = sizeof(g_gdt) - 1;
    g_gdtr.base  = (uint64_t)(uintptr_t)&g_gdt;
    __asm__ volatile("lgdt %0" : : "m"(g_gdtr));
    __asm__ volatile("ltr %0" : : "r"(SEL64_TSS));

    // 串口留证：内核选择子必须仍是 08/10（不变），用户段 23/2B，TSS 30
    dbg64_str("[X64] gdt kcode=08 kdata=10 udata=23 ucode=2B tss=30 limit=");
    dbg64_dec((uint64_t)g_gdtr.limit);
    dbg64_str(" usr_ok=");
    dbg64_dec(gdt_entry_raw64(4) != 0 && gdt_entry_raw64(5) != 0 ? 1 : 0);
    dbg64_nl();
}

// 自检/调试用：返回 GDT 第 index 项的原始 8 字节（未对齐读，按字节拼）。越界返回 0。
uint64_t gdt_entry_raw64(int index) {
    if (index < 0 || index >= (int)(sizeof(g_gdt) / sizeof(g_gdt[0]))) return 0;
    const uint8_t* b = (const uint8_t*)&g_gdt[index];
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | b[i];
    return v;
}

// ==================== ★ v0.11.9：KPTI 的 GDT/TSS/IDT 搬家 + 门重定向 ====================
// 为什么必须搬：KPTI 打开后用户地址空间里没有内核高半区。而 CPU 处理 "ring3 → ring0"
// （int / 异常 / IRQ）时要用三样东西，它们必须**在两张表里都映射**：
//   ① IDTR.base（取门描述符）  ② GDT 里的 TSS 描述符 → TSS.rsp0（取新栈）  ③ 门目标（取指）
// 所以这三样各拷一份到共享入口区（KPTI64_BASE），之后所有写操作都走 g_idtp / g_tss_active。
// 打点由 kernel/kpti64.cpp 负责；本文件只保证"拷过去的那份是对的"。
extern "C" void apic64_spurious_stub64() __attribute__((weak));   // apic64.cpp（只进系统内核）

static void k64_write_tss_desc64(uint8_t* gdt, uint64_t tss_base) {
    const uint32_t limit = sizeof(TSS64) - 1;
    GDTEntry64* e = (GDTEntry64*)(gdt + 6 * 8);
    e->limit_low = (uint16_t)(limit & 0xFFFF);
    e->base_low  = (uint16_t)(tss_base & 0xFFFF);
    e->base_mid  = (uint8_t)((tss_base >> 16) & 0xFF);
    e->access    = 0x89;                                   // P=1 DPL=0 类型 0x9（64 位可用 TSS）
    e->gran      = (uint8_t)((limit >> 16) & 0x0F);
    e->base_high = (uint8_t)((tss_base >> 24) & 0xFF);
    TSSEntry64* hi = (TSSEntry64*)e;
    hi->base_upper = (uint32_t)(tss_base >> 32);
    hi->reserved   = 0;
}

uint64_t x86_64_kpti_idt_base64() { return (uint64_t)(uintptr_t)g_idtp; }
uint64_t x86_64_kpti_gdt_base64() { return g_gdtr.base; }
uint64_t x86_64_kpti_gate_target64(int num) {
    if (num < 0 || num > 255) return 0;
    const IDTEntry64* e = &g_idtp[num];
    return (uint64_t)e->off_low | ((uint64_t)e->off_mid << 16) | ((uint64_t)e->off_high << 32);
}

int x86_64_kpti_enable64(uint64_t idt_va, uint64_t gdt_va, uint64_t tss_va, uint64_t entry_rsp) {
    if (!idt_va || !gdt_va || !tss_va || !entry_rsp) return -1;

    // ---- ① GDT 副本 + ② TSS 副本（描述符 base 指向副本本身）----
    uint8_t* dg = (uint8_t*)(uintptr_t)gdt_va;
    const uint8_t* sg = (const uint8_t*)&g_gdt;
    for (uint32_t i = 0; i < sizeof(g_gdt); i++) dg[i] = sg[i];
    TSS64* dt = (TSS64*)(uintptr_t)tss_va;
    const uint8_t* st = (const uint8_t*)&g_tss;
    for (uint32_t i = 0; i < sizeof(TSS64); i++) ((uint8_t*)dt)[i] = st[i];
    dt->rsp0 = entry_rsp;                                  // ring3 → ring0 的落脚栈
    k64_write_tss_desc64(dg, tss_va);
    g_tss_active = dt;
    g_gdtr.base  = gdt_va;
    __asm__ volatile("lgdt %0" : : "m"(g_gdtr));
    __asm__ volatile("ltr %0"  : : "r"(SEL64_TSS));

    // ---- ③ IDT 副本 + 门重定向（本来指向内核高半区 isrN_64 的门，改指向共享蹦床）----
    IDTEntry64* di = (IDTEntry64*)(uintptr_t)idt_va;
    for (int i = 0; i < 256; i++) di[i] = g_idt[i];
    g_idtp = di;
    for (int v = 0; v < 256; v++) {
        if (!(g_idtp[v].type_attr & 0x80)) continue;        // P=0：未安装的门不动
        const uint64_t t = kpti64_tramp_raw64(v);
        if (!t) continue;                                   // 这个向量没有蹦床（本来也装不了）
        const uint64_t cur = x86_64_kpti_gate_target64(v);
        int matched = 0;
        if (v < 48 && cur == (uint64_t)(uintptr_t)kIsrTable[v]) matched = 1;
        if (v == 128 && cur == (uint64_t)(uintptr_t)isr128_64) matched = 1;
        if (v == 255 && apic64_spurious_stub64 &&
            cur == (uint64_t)(uintptr_t)apic64_spurious_stub64) matched = 1;
        if (!matched) continue;                             // 不是内核高半区的桩：不碰
        g_idtp[v].off_low  = (uint16_t)(t & 0xFFFF);
        g_idtp[v].off_mid  = (uint16_t)((t >> 16) & 0xFFFF);
        g_idtp[v].off_high = (uint32_t)((t >> 32) & 0xFFFFFFFF);
        g_idtp[v].zero     = 0;
    }
    g_idtr.limit = (uint16_t)(sizeof(g_idt) - 1);
    g_idtr.base  = idt_va;
    __asm__ volatile("lidt %0" : : "m"(g_idtr));
    return 0;
}

// ==================== PIC ====================
static void pic_remap() {
    outb64(0x20, 0x11); io_wait64();    // ICW1
    outb64(0xA0, 0x11); io_wait64();
    outb64(0x21, 0x20); io_wait64();    // ICW2：主片 -> 0x20
    outb64(0xA1, 0x28); io_wait64();    //       从片 -> 0x28
    outb64(0x21, 0x04); io_wait64();    // ICW3：主片 IRQ2 接从片
    outb64(0xA1, 0x02); io_wait64();
    outb64(0x21, 0x01); io_wait64();    // ICW4：8086 模式
    outb64(0xA1, 0x01); io_wait64();
    outb64(0x21, 0xFF);                 // 先屏蔽全部，由各驱动按需放开
    outb64(0xA1, 0xFF);
}

// ---- APIC 接管后的 EOI / 掩码分派（实现在 kernel/apic64.cpp，只进系统内核）----
// 用 weak 声明：安装程序内核不链接 apic64.cpp，这两个符号为空，下面两个函数自然
// 退化回纯 8259 路径（安装内核 g_irq_mode64 恒为 0，根本不会走到 APIC 分支）。
extern "C" void apic64_eoi64()                   __attribute__((weak));
extern "C" void apic64_unmask_irq64(uint8_t irq) __attribute__((weak));

// 中断结束（EOI）统一入口 —— 按 g_irq_mode64 分派两条完全不同的路径：
//   * PIC 模式（默认）：写 8259 的 EOI（从片 0xA0 先写，再主片 0x20）；
//   * APIC 模式：**必须**写 LAPIC 的 EOI 寄存器（0xB0），写 8259 完全无效
//     （PIC 的 IMR 此时已全 1，8259 也不再投递）—— 漏掉这一步的表现是"中断只来一次"。
// 调用点保持原样（本文件里 PIT/键盘/鼠标/ATA 与 default 分支都走这里）。
static void pic_eoi(uint8_t irq) {
    if (g_irq_mode64 == 1) {                     // APIC：EOI 走 LAPIC（实现在 apic64.cpp）
        if (apic64_eoi64) apic64_eoi64();
        return;
    }
    if (irq >= 8) outb64(0xA0, 0x20);
    outb64(0x20, 0x20);
}

static void pic_unmask(uint8_t irq) {
    const uint16_t port = (irq < 8) ? 0x21 : 0xA1;
    const uint8_t bit = (uint8_t)(irq & 7);
    uint8_t mask = inb64(port);
    mask &= (uint8_t)~(1u << bit);
    outb64(port, mask);
}

// 公开版本：驱动可调用它开放自己的中断线（x86_64.h 有声明）。
// 注意：从片（IRQ8..15）只有主片 IRQ2 也被开放时才会真正到达 CPU。
void pic_unmask64(uint8_t irq) {
    if (g_irq_mode64 == 1) {                     // APIC：改 IOAPIC 重定向表（PIC 已全屏蔽）
        if (apic64_unmask_irq64) apic64_unmask_irq64(irq);
        return;
    }
    if (irq >= 8) {
        pic_unmask(2);          // 级联：先放开主片的 IRQ2
    }
    pic_unmask(irq);
}

// ---- 设备中断入口（驱动提供，weak：未链接时不报错）----
extern "C" void irq1_handler()  __attribute__((weak));    // input.cpp：PS/2 键盘
extern "C" void irq12_handler() __attribute__((weak));    // input.cpp：PS/2 鼠标
extern "C" void irq14_handler() __attribute__((weak));    // 将来的 ATA 完成中断

// ==================== IDT 诊断（排障用，可保留）====================
static void idt_diag_dump() {
    dbg64_str("[X64] isr32=");
    dbg64_hex64((uint64_t)(uintptr_t)isr32_64);
    dbg64_str(" table[32]=");
    dbg64_hex64((uint64_t)(uintptr_t)kIsrTable[32]);
    dbg64_nl();
    const uint8_t* e = (const uint8_t*)&g_idtp[32];
    dbg64_str("[X64] idt[32]=");
    for (int i = 0; i < 16; i++) { dbg64_hex64(e[i]); dbg64_str(" "); }
    dbg64_nl();
    dbg64_str("[X64] idt[32] sel=");
    dbg64_hex64((uint64_t)e[2] | ((uint64_t)e[3] << 8));
    dbg64_str(" attr=");
    dbg64_hex64(e[5]);
    dbg64_str(" idtr.limit=");
    dbg64_hex64(g_idtr.limit);
    dbg64_str(" idtr.base=");
    dbg64_hex64(g_idtr.base);
    dbg64_nl();
}

// ==================== PIT（IRQ0，250Hz）====================
// ==================== ★ v0.9.2：墙钟锚点（RTC）====================
// 判据为什么要它：用户要求"启动动画必须完整播放 3~5 秒"。按 PIT tick 算得到的 4000 ms 在 TCG 下
//   只有 ~2.1 个墙钟秒（虚拟时钟比墙钟快 ~1.9 倍），屏上看起来就是"瞬间闪过"。
//   这里用 RTC（QEMU/VMware 的 RTC 都来自宿主时间）当墙钟基准，算出一个换算系数。
// 边界（如实）：RTC 只有 1 秒精度，所以窗口越短误差越大；这里要求 >= 2 秒窗口，
//   并且只接受 300..8000 这种合理区间，其余一律返回 0（= 未知，调用方按 1000 走，即老行为）。
static uint32_t g_wall_rtc0 = 0;
static uint64_t g_wall_tick0 = 0;
static int      g_wall_anchor_ok = 0;

void wall64_set_anchor(void) {
    int hh = 0, mm = 0, ss = 0;
    rtc_get_time64(&hh, &mm, &ss);
    g_wall_rtc0 = (uint32_t)(hh * 3600 + mm * 60 + ss);
    g_wall_tick0 = g_ticks64;
    g_wall_anchor_ok = 1;
}

int wall64_ratio_x1000(void) {
    if (!g_wall_anchor_ok) return 0;
    int hh = 0, mm = 0, ss = 0;
    rtc_get_time64(&hh, &mm, &ss);
    const uint32_t now_s = (uint32_t)(hh * 3600 + mm * 60 + ss);
    const uint32_t ds = (now_s + 86400u - g_wall_rtc0) % 86400u;
    const uint64_t dt_ms = (uint64_t)(g_ticks64 - g_wall_tick0) * (uint64_t)TICK_MS_64;
    if (ds < 2 || dt_ms == 0) return 0;
    const uint64_t rps = dt_ms / (uint64_t)ds;
    if (rps < 300 || rps > 8000) return 0;
    return (int)rps;
}

void pit_init64(uint32_t freq_hz) {
    if (freq_hz == 0) freq_hz = PIT_HZ_64;
    uint32_t div = 1193182u / freq_hz;
    if (div == 0) div = 1;
    if (div > 65535) div = 65535;
    outb64(0x43, 0x36);                                 // 通道 0，先低后高，方式 3
    outb64(0x40, (uint8_t)(div & 0xFF));
    outb64(0x40, (uint8_t)((div >> 8) & 0xFF));
    pic_unmask(0);
}

uint32_t ticks64() { return (uint32_t)g_ticks64; }

// ==================== 中断分发 ====================
extern "C" void schedule64(pt_regs64* r);       // 弱默认实现见文件末尾
// int 0x80 系统调用分发器（kernel/syscall64.cpp）。weak：未链接时 int 0x80 退化为
// 返回 -1，而不是链接失败（见下面 isr_handler64 的 no==128 分支）。
extern "C" void syscall64_dispatch64(pt_regs64* r) __attribute__((weak));
// 蓝屏入口（kernel/panic64.cpp，本轮接线）：CPU 异常时把现场交过去画 BSOD。
// weak：panic64.cpp 只进系统内核，安装程序内核里没有它 —— 那时保持"打点 + 停机"的老行为。
extern "C" void panic64_cpu_exception64(uint64_t int_no, void* frame) __attribute__((weak));
// ★ A4-5：ring3 的 CPU 异常 -> 信号（kernel/sig64.cpp）。返回 1 = 已处理（帧已改写：要么进了
//   用户 handler、要么这个进程按"默认动作"死掉 —— **内核继续跑**，不再 PANIC 整机）。
//   weak：保持"没链接这个模块 = 老行为（PANIC）"的既有性质；只有 ring3 的异常才会走它。
extern "C" int sig64_user_fault64(uint64_t int_no, pt_regs64* r) __attribute__((weak));
// ★ v0.9.20：DRM 事件投递的 tick 钩子（kernel/drm64.cpp）。PAGE_FLIP 带 EVENT 时事件登记在
//   内核里，由这里在下一个 4 ms tick 真正入队 —— 这就是"提交后立即返回、帧边界再投递"。
//   weak：安装介质内核不链 drm64.cpp —— 那时指针为 0，一个字节的行为都不变。
extern "C" void drm64_tick64(void) __attribute__((weak));
// ★ v0.12.16e：网卡收帧的 tick 钩子（kernel/net64.cpp 的 net64_tick64）。ISR 里只搬 FIFO。
//   weak：安装介质内核不链 net64/sock64 时指针为 0，一个字节的行为都不变。
extern "C" void net64_tick64(void) __attribute__((weak));

extern "C" void isr_handler64(pt_regs64* r) {
    const uint64_t no = r->int_no;
    g_irq_total64++;
    g_irq_total64++;
    // ★ v0.12.0：从 ring3 进来的第一件事 —— AC=0（SMAP 生效）。SMAP 没开时是空操作。
    ISO64_CLAC_ON_ENTRY();
    if (no == 32) {
        g_ticks64++;
        if (drm64_tick64) drm64_tick64();       // ★ v0.9.20：DRM 事件投递（无事件时只读一个 int）
        if (net64_tick64) net64_tick64();       // ★ v0.12.16e：把网卡环搬进软件 FIFO（防盲窗丢帧）
        pic_eoi(0);
        ISO64_TICK64();                          // ★ v0.12.0：SMAP 探针模式的"重新武装"钩子（非探针模式为空）
        schedule64(r);
        return;
    }
    if (no == 128) {
        // ---- int 0x80：系统调用（自有 ABI，见 kernel/syscall64.h 顶部说明）----
        // 分发器由 kernel/syscall64.cpp 提供；这里用 weak 声明：万一某个内核裁剪掉
        // 了它，也不会链接失败，只是把返回值置 -1 后原样回到用户态。
        if (syscall64_dispatch64) syscall64_dispatch64(r);
        else r->rax = (uint64_t)-1;
        return;
    }
    if (no >= 32 && no < 48) {          // IRQ 32..47
        const uint8_t irq = (uint8_t)(no - 32);
        if (irq == 7 || irq == 15) {    // 伪中断：不回应 EOI
            return;
        }
        // ---- 设备中断路由 ----
        // 驱动提供 C 链接的入口；用 weak 声明，未链接该驱动时不会链接失败。
        if (irq == 1)  { if (irq1_handler)  irq1_handler();  pic_eoi(1);  return; }   // PS/2 键盘
        if (irq == 12) { if (irq12_handler) irq12_handler(); pic_eoi(12); return; }   // PS/2 鼠标（从片）
        if (irq == 14) { if (irq14_handler) irq14_handler(); pic_eoi(14); return; }   // IDE 主通道
        pic_eoi(irq);
        return;
    }
    if (no < 32) {
        // ★ A4-5：**先**问信号层 —— 用户态异常只杀该进程（#PF/#GP/#UD/#DE/... -> SIGSEGV/SIGILL/
        //   SIGFPE），有 handler 就进 handler；不可恢复的（#DF/#TS/#MC）与内核态异常照旧 PANIC。
        //   为什么放在打点之前：这条路径现在是"正常的进程生命周期事件"，不该再喊 [PANIC]。
        if (sig64_user_fault64 && sig64_user_fault64(no, r)) return;
        // ★ v0.12.0：内核态的 #PF 先问 SMAP 层 —— "内核碰了用户页却没开窗"是一类**可归属**的错，
        //   处置是只杀当前进程（SIGSEGV），不 PANIC 整机（默认）。探针模式下它会关掉 SMAP 让指令重试，
        //   一次启动就能把清单收全。不是 SMAP 的 #PF 一律原样落到下面的 PANIC。
        if (ISO64_SMAP_FAULT(r)) return;
        // 把出错上下文打全：只知道"异常号"没法定位（UEFI 路径下曾只报 exception 13，
        // 靠 RIP 才认出是在哪条指令）。RIP/CS/RFLAGS/ERR 都来自中断帧。
        dbg64_str("[PANIC] cpu exception ");
        dbg64_dec(no);
        dbg64_str(" err=");
        dbg64_hex64(r->err_code);
        dbg64_str(" rip=");
        dbg64_hex64(r->rip);
        dbg64_str(" cs=");
        dbg64_hex64(r->cs & 0xFFFF);
        dbg64_str(" rflags=");
        dbg64_hex64(r->rflags);
        dbg64_str(" rsp=");
        dbg64_hex64(r->rsp);
        dbg64_str(" cr2=");
        { uint64_t cr2; __asm__ volatile("mov %%cr2, %0" : "=r"(cr2)); dbg64_hex64(cr2); }
        dbg64_nl();
        // ---- 接到本轮的蓝屏实现（kernel/panic64.cpp）：真实 CPU 异常也画 BSOD 屏 ----
        // 原打点（[PANIC] cpu exception ...）在上面照旧保留，只是不再直接停机。
        if (panic64_cpu_exception64) panic64_cpu_exception64(no, (void*)r);
        for (;;) __asm__ volatile("cli; hlt");
    }
}

// ==================== 平台初始化 ====================
void x86_init64() {
    __asm__ volatile("cli");

    pic_remap();
    tss_init(0x80000);                  // rsp0 先用安全区，任务系统落地后会改成任务栈
    idt_build();

    g_idtr.limit = sizeof(g_idt) - 1;
    g_idtr.base  = (uint64_t)(uintptr_t)&g_idt;
    __asm__ volatile("lidt %0" : : "m"(g_idtr));

    pit_init64(PIT_HZ_64);

    // ★ v0.11.9：KPTI（双页表 + 共享入口区）。位置讲究：
    //   * 必须在 TSS/IDT 建好之后（要拷它们、要重定向门）；
    //   * 必须在第一次 sti 之前（kmain64 在本函数返回后立刻 sti）—— 否则第一发 PIT
    //     可能落在一张"门已重定向但地图还没挂上"的中间态里；
    //   * 必须在 mem_init_64 之后（要 page_alloc_64）。
    (void)kpti64_init64();



    idt_diag_dump();

    dbg64_str("[X64] PIC remapped, IDT/TSS loaded, PIT ");
    dbg64_dec(PIT_HZ_64);
    dbg64_str("Hz");
    dbg64_nl();
}

// ==================== RTC（CMOS 0x70/0x71）====================
static uint8_t cmos_read64(uint8_t reg) {
    outb64(0x70, reg);
    return inb64(0x71);
}
static int bcd64(int v) { return (v & 0x0F) + ((v >> 4) * 10); }

void rtc_init64() { (void)cmos_read64(0x00); }

void rtc_get_time64(int* h, int* m, int* s) {
    *h = bcd64(cmos_read64(0x04));
    *m = bcd64(cmos_read64(0x02));
    *s = bcd64(cmos_read64(0x00));
}

void rtc_get_date64(int* y, int* mo, int* d, int* wd) {
    *y  = bcd64(cmos_read64(0x09)) + 2000;
    *mo = bcd64(cmos_read64(0x08));
    *d  = bcd64(cmos_read64(0x07));
    *wd = bcd64(cmos_read64(0x06));
}

// ==================== ★ v0.12.4：RTC -> Unix 纪元秒（UTC）====================
// 为什么需要（这是 TLS 前必须先修的真缺陷）：本内核的 clock_gettime(CLOCK_REALTIME) 原来返回的是
//   **开机以来的秒数**（PIT tick 换算），也就是"1970-01-01 加几十秒"。mbedTLS 判定证书有效期走
//   mbedtls_time() -> libc time() -> clock_gettime(CLOCK_REALTIME)，于是**任何真站点的证书都会被
//   判成 not valid yet / has expired**。这类失败很容易被误读成"TLS 实现不对"，所以先把时间基准修对。
// 做法：CMOS（0x70/0x71）读 年/月/日/时/分/秒 -> 用 Hinnant 的 days_from_civil 换成 Unix 秒，
//   作为 CLOCK_REALTIME 的锚点（第一次取用时就地取，之后加 tick 增量）。CLOCK_MONOTONIC 不受影响。
// 边界（如实）：
//   ① 依赖 RTC 走 UTC（QEMU/VMware 默认 base=utc）。若宿主 RTC 是本地时间，锚点会带时区偏移；
//      这条由下一步的 SNTP 校时彻底解决，这里只当"粗基准"（几百毫秒~几小时的误差都能让证书过）。
//   ② RTC 只有 1 秒精度。
//   ③ 状态寄存器 B 的 BCD/24h 位**真读**（不是硬编码 BCD），12 小时制的 PM 位按 SDM 处理。
static uint32_t cmos_num64(uint8_t reg, uint8_t stb) {
    uint32_t v = cmos_read64(reg);
    if ((stb & 0x04) == 0) v = (v & 0x0F) + ((v >> 4) * 10);    // BCD -> 二进制
    return v;
}
// 公历 -> 1970-01-01 起的天数（Howard Hinnant 算法；纯整数，无浮点、无 libc）
static int64_t days_from_civil64(int64_t y, uint32_t m, uint32_t d) {
    y -= (m <= 2) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = (uint32_t)(y - era * 400);                       // [0, 399]
    const uint32_t doy = (153u * (m + (m > 2 ? (uint32_t)-3 : 9u)) + 2u) / 5u + d - 1u;
    const uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;        // [0, 146096]
    return era * 146097 + (int64_t)doe - 719468;
}

uint64_t rtc_epoch64(void) {
    const uint8_t stb = cmos_read64(0x0B);
    uint32_t s = 0, mi = 0, h = 0, d = 0, mo = 0, y = 0;
    int stable = 0;
    for (int tries = 0; tries < 8 && !stable; tries++) {
        const uint32_t s0 = cmos_num64(0x00, stb);
        s  = s0;
        mi = cmos_num64(0x02, stb);
        h  = cmos_read64(0x04);                                       // PM 位要在 BCD 换算前取
        const int pm = ((stb & 0x02) == 0) && (h & 0x80) != 0;
        h &= 0x7Fu;
        if ((stb & 0x04) == 0) h = (h & 0x0F) + ((h >> 4) * 10);
        if ((stb & 0x02) == 0) {                                      // 12 小时制
            if (h == 12) h = 0;
            if (pm) h += 12;
        }
        d  = cmos_num64(0x07, stb);
        mo = cmos_num64(0x08, stb);
        y  = cmos_num64(0x09, stb);
        if (cmos_num64(0x00, stb) == s0) stable = 1;                  // 秒没翻过去 -> 这一年月日时分秒是同一时刻
    }
    if (!stable) return 0;
    if (y > 99 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) return 0;
    const int64_t days = days_from_civil64((int64_t)y + 2000, mo, d);
    if (days < 0) return 0;                                           // 2000 年之前：RTC 明显没走对
    return (uint64_t)(days * 86400 + (int64_t)h * 3600 + (int64_t)mi * 60 + (int64_t)s);
}

// ==================== 调度钩子（弱默认实现）====================
// kernel/task64.cpp 落地后提供强符号覆盖它。
extern "C" __attribute__((weak)) void schedule64(pt_regs64* r) { (void)r; }
