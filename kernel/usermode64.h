// usermode64.h - Vimtu64 用户态（ring3）最小支撑：用户页 + 进出 ring3 + 回收
//
// 与 32 位的关系：32 位构建没有用户态（全程 ring0），本文件是 64 位专有的"应用层"地基。
//
// 用户地址空间（VA 选在 4GiB 以上）：
//   loader（boot/loader64.asm:lm64_build_paging）只把 0..4GB 做了恒等映射，4GiB 以上
//   在 PML4[0] 里还没有 PDPT 项 —— 对内核完全空闲，正好给用户态用；而且内核正在用的
//   低 4GB 因此不会被套上用户权限。用户页要求 PML4E[0]/PDPTE/PDE/PTE 四级都打开 U/S。
//
// 串口打点（自动验收 grep，格式勿改）：
//   [USER64] map code=<va> stack=<va> code_pages=<n> stack_pages=<n>
//   [USER64] enter ring3 entry=<va> rsp=<va>
//   [USER64] back to kernel (ring0)
//   [USER64] selftest PASS / [USER64] selftest FAIL mask=<n>
#pragma once
#include <stdint.h>
#include "x86_64.h"      // pt_regs64 / SEL64_* / PR64_SIZE

// ==================== 用户内存布局（唯一定义点）====================
// 整个用户地址空间 = **一个 16 MiB 的窗口**：4GiB .. 4GiB+16MiB。
//   ★ A4-2b-2：从 1 MiB 放大到 16 MiB。为什么（一句话的内存账）：
//     1 MiB 窗口 = 装载区 64 KiB + 栈 16 KiB + brk 64 KiB + mmap 448 KiB；tcc 的映像 276 KiB
//     进 mmap 区、驱动再换一块栈之后只剩 ~148 KiB 堆，而 tcc 启动期（tcc_new -> tccpp_new/
//     tccelf_new）实测就要 ~169 KB —— 于是 `tcc: error: memory full (malloc)`。
//     放大后 tcc 的堆有 ~15 MiB（16 MiB - 0x90000 - 映像 - 驱动换的栈）。
//   ★ 尺寸只影响**范围判定**：页表页/物理页只在 user64_map_page64()/user64_map_phys_page64()
//     被调用时按 VA 惰性分配（见本文件 "页级原语" 段），没有任何按窗口尺寸预建的循环。
//     自动验收对照 boot 打点：`[USER64] window bytes=<n> free_pages=<n>/<n> lazy=1`
//     （1 MiB 与 16 MiB 两份内核在同一启动点上打印的 free_pages 必须完全一样）。
// 窗口内分区（**所有已用地址一个字都不动**，只有 mmap 区上界从 1 MiB 抬到 16 MiB）：
//   4GiB + 0x00000 .. USER64_STACK_VA64   ELF64 装载区（PT_LOAD 段按 p_vaddr 落在这里；64 KiB）
//   USER64_STACK_VA64 .. +16KiB           用户栈（VAP64 演示与 ELF64 共用；ELF 初始栈也建在这）
//   4GiB + 0x40000 .. +0x40000+64KiB      brk 区（Linux brk(12) 的固定可写区）
//   4GiB + 0x60000                        shell 的终端邮箱（kernel/terminal64.cpp 的 SH64_MAIL_VA64）
//   USER64_TEST_VA64 .. +4KiB             自检临时页（user64_selftest64 用完即解除映射）
//   4GiB + 0x90000 .. 4GiB+16MiB          mmap 碰撞分配器（Linux mmap(9)；放大后 ~15.4 MiB）
// ★ 分区互不重叠这一条由 syscall64_selftest64 的 bit0 断言把关（改常量先跑它）。
static const uint64_t USER64_CODE_VA64      = 0x0000000100000000ULL;  // 4GiB：用户代码/入口
static const uint64_t USER64_STACK_VA64     = 0x0000000100010000ULL;  // 4GiB+64KiB：用户栈底
static const uint64_t USER64_TEST_VA64      = 0x0000000100080000ULL;  // 自检用测试页（窗口内）
// ★ v0.9.42（P0.1）：从 16 MiB 放大到 **1008 MiB = 1GiB - 16MiB**。
//   为什么必须放大（两个实测红项的同一个根因，见 docs/多生态加载盘点与路线图.md §5）：
//     ① 425 KB 的静态 musl 自己的 PT_LOAD 落在 4GiB+8MiB，而旧装载区顶只有 4GiB+6MiB
//        （16MiB - 8MiB(SHM) - 2MiB(DEV)）-> `[ELF64] exec reject reason=outside-user-window`；
//     ② vpkg 装 .deb 时 file_pool() 一次要 1 MiB 的 mmap，而旧 mmap 区只有 ~5.4 MiB，
//        已被 xz 的 8 MiB 字典等 bump 掉 -> `[VPKG] installed files pool full used=0`。
//   为什么是 1008 而不是 1024（= 1GiB）：PDPT[4] 覆盖 4GiB..5GiB 恰好 1 GiB，而
//     USER64_FB_VA64 = 5GiB 就落在这条 PDPT 的正上方边界上；proc64/syscall64 两处自检都要求
//     `USER64_FB_VA64 > USER64_CODE_VA64 + USER64_WINDOW_BYTES64`（严格大于），所以窗口顶必须
//     比 5GiB 低至少一页。取 16 MiB 间隙（数字好记、且远大于任何单页需求）。
//   为什么不会撑爆页池：页表与物理页都是**惰性**分配（user64_map_page64 / user64_map_phys_page64
//     被调用时才建），全文件没有任何"按窗口尺寸预扫"的循环；进程回收 p64_release_area64 只走
//     512 个 PDE 且对空表立刻 continue，与窗口大小无关。
//   窗口内各分区（装载区/栈/brk/终端邮箱/自检页/mmap 起点）**一个地址都没动**，只有 mmap 区
//     的上界跟着抬到 USER64_LOADER_BIG_TOP_VA64。
static const uint64_t USER64_WINDOW_BYTES64 = 1008ULL * 1024ULL * 1024ULL; // 1GiB - 16MiB
// ★ v0.12.4：16 KiB -> **64 KiB**（4 页 -> 16 页）。为什么必须放大：
//   第一份真 TLS（mbedTLS 3.6，TLS 1.2 客户端 + RSA-2048 链校验 + ECDHE）的握手栈用量
//   远超 16 KiB —— 握手阶段会叠 record 解析帧、x509 链校验帧、bignum 临时量。
//   不放大就会在握手深处 ring3 #PF（cr2 正好落在这 16 KiB 的底边外侧），
//   现场看起来像"TLS 实现不对"，其实是栈不够。
//   空间够不够：v0.14.2 第十五批实测 **不够** —— 浏览器里 Duktape 在这些页面上把 64 KiB 用光，
//   `[SIG64] fault … cr2=0x10000FFF8 rip=<duktape 序言压栈>` 就是在栈底外侧写的现场。
//   现在把栈放到**不搬栈底**能给到的上限 252 KiB（63 页，栈顶 4GiB+0x3F000），
//   同时把 brk 固定区从 4GiB+256KiB 上移到 4GiB+320KiB 腾出这 64 KiB：
//     syscall64_selftest64 的 bit0 核对「栈顶 < brk 底」（严格大于关系，所以留 4 KiB 余量）、
//     「brk 底+64KiB <= mmap 起点」（brk 顶正好停在 SH64_MAIL_VA64 = 4GiB+384KiB）。
//   ★ 改这个常量必须同时改 user/{busybox,tcc,lua,make,micropython}/*drv.c 的 `old_top`
//     （tools/drv_stack_gate.py 把关，漏改 = 构建直接失败；写错 = ring3 一进去就 #PF）。
static const uint64_t USER64_STACK_BYTES64  = 252ULL * 1024ULL;       // 用户栈 252KiB = 63 页
static const uint64_t USER64_BRK_VA64       = 0x0000000100050000ULL;  // 4GiB+320KiB：brk 固定区（原 +256KiB）
static const uint64_t USER64_BRK_BYTES64    = 64ULL * 1024ULL;        // 64KiB
static const uint64_t USER64_MMAP_VA64      = 0x0000000100090000ULL;  // 4GiB+576KiB：mmap 起点
static const uint64_t USER64_MMAP_MIN_BYTES64 = 64ULL * 1024ULL;      // mmap 至少要有这么多可用
// ★ A4-2b-2：解释器（PT_INTERP）的固定装载窗上界 = 4GiB+1MiB（= 放大前的窗口顶）。
//   为什么不让它跟着窗口一起变大：elf64.cpp 把解释器**钉在窗口顶部**（base = top - span），
//   而 tests/dynlink64_test.py 把解释器基址的落点上界钉在 4GiB+1MiB（本批不动那条验收断言）。
//   固定下来 = 解释器地址与放大前逐字节相同；窗口放大只抬高 mmap 区的上界。
static const uint64_t USER64_INTERP_TOP_VA64 = 0x0000000100100000ULL; // 4GiB+1MiB（与放大前的窗口顶重合）
// ★ 本批（Linux 应用）：**大解释器 / 大映像**能用的窗口上界 = DEV 窗下沿
//   = 窗口顶 - (SHM 窗 8 MiB + DEV 窗 2 MiB)。
//   为什么不是窗口顶：窗口顶那 10 MiB 被 proc64.h 的 DEV64_WINDOW_VA64 / SHM64_WINDOW_VA64 占着
//   （里面是设备 BAR 与 shm 共享页 —— 被 ELF 映像或 mmap 覆盖会变成"进程自己的页"，退出时整片
//   还回页池，症状极难查）。所以**映像/库/大解释器的可用上界**停在 DEV 窗下沿。
//   ★ 真缺陷修复（v0.5.5）：这里原来写的是 `16MiB - (2MiB + 256KiB)` —— 那是 **v0.5.0 之前**
//     的 SHM 窗大小。v0.5.0 把 SHM 窗放大到 8 MiB（SLOT 2MiB × 4 槽）之后，这条式子仍按 256 KiB
//     算，于是本值比真正的 DEV 窗下沿**高 7.75 MiB**：映像/mmap 的上界越过了设备窗与 shm 窗。
//     proc64 的自检 bit3（`selftest FAIL mask=8`）一直抓得到，但只有跑 tests/explorer64_test.py
//     这一类会读自检结果的用例才看得见 —— 属于"红灯挂着没人看"。修法 = 按 8 MiB 重算。
// ★ v0.9.42：式子改用 USER64_WINDOW_BYTES64（原先把 16 MiB 写死成字面量，改窗口就会静默错位，
//   而 proc64.h 的 static_assert 只核对"它等于 DEV64_WINDOW_VA64"，不核对"它由窗口推导"）。
static const uint64_t USER64_LOADER_BIG_TOP_VA64 =
    USER64_CODE_VA64 + USER64_WINDOW_BYTES64
    - (8ULL * 1024ULL * 1024ULL + 2ULL * 1024ULL * 1024ULL); // = DEV64_WINDOW_VA64

// ★ A1：用户态**帧缓冲映射区**（5GiB 起，上限 40MiB —— 4K 后备缓冲 3840x2160x4 = 33MiB）。
//   为什么单开一块、而不是放进上面那个用户窗口：
//     1) 1MiB 装不下后备缓冲（1280x800 就要 4MiB；A4-2b-2 放大到 16 MiB 也仍然不该把
//        显存页混进"进程自己的地址空间"——见下一条）；
//     2) 这一块落在 PML4[0] 的 **PDPT[5]**，而进程回收（kernel/proc64.cpp 的
//        proc64_release_user_area64）只走 PDPT[4] —— 显存页是**内核的后备缓冲物理页**，
//        绝不能被当成"进程自己的页"回收（那是双重释放，症状极难查）。
//   逐页映射由 user64_map_phys_page64() 做（内核把物理页挂到用户页表，用户直接读写）。
static const uint64_t USER64_FB_VA64       = 0x0000000140000000ULL;    // 5GiB
// ★ v0.10.5：这块映射区是**三段首尾相接**的（谁都不能压在别人身上）：
//     [0, 8 MiB)           framebuffer（fb_map 把 fb_surface_phys64 的页挂上来）
//     [+8 MiB, +72 MiB)    DRM 映射窗（kernel/drm64.h：DRM64_MAX_FB64=8 槽 × 8 MiB）
//     [+72 MiB, +88 MiB)   wl 合成器 surface 映射窗（kernel/wl64.h：8 槽 × 2 MiB）
//   40 -> 56 MiB 就是为了给 wl 的映射窗腾出**不重叠**的一段：v0.10.5 曾经把它塞在
//   +24..+40 MiB（DRM 槽 2/3 上；后来又在 +40..+56 撞 slot 4/5），实测 wmfull64_test 红：拖动残留拖影、
//   还原出来的背景里有纯黑像素 —— 合成器读到了别人的缓冲。
//  ★ DRM 窗的**最坏情况**：kernel/drm64.h 的 DRM64_UVA_BASE_OFFSET64(8 MiB) +
//  DRM64_MAX_FB64(8 槽) * DRM64_UVA_SLOT_BYTES64(8 MiB) = 72 MiB。
//  （drm64.h 的头注释写着"4 个槽"，但常量是 8 —— 按常量算，不然 wl 窗会压在 slot 4/5 上，
//    实测 wmfull64_test 会剩一块稳定的 24x14 px 拖影。）
static const uint64_t USER64_FB_DRM_END64  = 72ULL * 1024ULL * 1024ULL;  // DRM 窗结束偏移
// ★ v0.14.2 第十八批（扩表批）：wl 窗 16 MiB -> **24 MiB**（槽位 2 -> 6，每槽 4 MiB），
//   所以 FB 映射区总长 88 -> **96 MiB**。上方到 KPTI(6 GiB) 还有 936 MiB 空隙，不动别的区。
static const uint64_t USER64_FB_BYTES64    = 96ULL * 1024ULL * 1024ULL;  // = 72 + wl 窗 24 MiB
// ★ v0.9.42：编译期把"窗口顶严格低于 FB 底、且窗口不越出 PDPT[4] 的 1 GiB"钉死。
//   两条都是硬约束：前者两条自检（proc64 selftest bit3 / syscall64 selftest bit0）只看运行时，
//   改常量时若写错就变成开机蓝屏；后者是 PDPT[4] 只覆盖 1 GiB，越过去就踩到 FB 的 PDPT[5]。
static_assert(USER64_CODE_VA64 + USER64_WINDOW_BYTES64 < USER64_FB_VA64,
              "用户窗口顶必须严格低于 USER64_FB_VA64（5GiB）");
static_assert(USER64_WINDOW_BYTES64 <= (1ULL << 30),
              "用户窗口不能超过 1 GiB（PDPT[4] 的覆盖范围）");
static_assert((USER64_WINDOW_BYTES64 & 0xFFFULL) == 0,
              "用户窗口必须是 4KiB 的整数倍");
// 自检（位掩码，0 = 全过）：用户页映射/权限位、iretq 帧字段、选择子/GDT 现场、范围校验
int user64_selftest64();

// 跑一个用户程序 blob：拷到用户代码页 -> 建映射 -> iretq 进 ring3 -> exit 后回到本函数。
// 返回 0 = 完整跑完（含收尾回收）；-1 = 参数/内存失败。代码页**只读**（A1 的汇编 blob 用这条）。
int user64_run_blob64(const void* blob, uint32_t size, const char* name);

// ★ A2：跑一个**用 C 写**的用户程序 blob（user/apps/*.c + user/lib/ 编出来的平铺 blob）。
// 与 user64_run_blob64 唯一的差别：用户代码页映射成**可写**（C 程序有 .data/.bss：errno、
// printf 的行缓冲、malloc 竞技场），其余（栈、iretq 帧、退出/回收）完全一样。
// 打点：多一行 `[USER64] capp map writable=1 size=<n> name=<n>`（既有那行格式不动）。
int user64_run_capp64(const void* blob, uint32_t size, const char* name);

// 用户窗口是否可用（批次 C：UEFI 下固件页表只读 -> 连 U/S 都写不进去 -> 必须如实返回 0）：
// 1 = 可用（BIOS 路径）；0 = 不可用（UEFI 路径，ring3 演示必须跳过，见 usermode64.cpp 的说明）。
int user64_available64();
// 从**指定入口/用户 rsp** 进 ring3 并等它回来（不映射/不回收任何页：ELF64 加载器自己
// 把段和栈准备好再调这里）。返回用户 exit 的退出码；-1 = 参数非法或本任务已在 ring3。
int user64_enter_at64(uint64_t entry, uint64_t user_rsp, const char* name);

// 从一份**现成的用户帧**进 ring3（批次 C：fork 出的子进程用）。
// 为什么需要它：fork 的子进程必须从"父进程 syscall 的下一条指令"继续、且寄存器状态与父
// 完全相同（只有 rax=0）—— 那就不能用 user64_enter_at64（它只给 entry/rsp、其余清零）。
// frame 必须来自一次真实的 ring3 系统调用帧（cs=0x2B / ss=0x23）。返回用户 exit 的退出码。
int user64_enter_frame64(const pt_regs64* frame, const char* name);

// ★ 多进程（批次 C）后"用户窗口"是**每进程私有**的（见 kernel/proc64.h）：
//   usermode64.cpp 里的页级原语（user64_map_page64 等）操作的都是**当前 CR3** 指向的那份
//   地址空间 —— 所以调用它们之前必须先 proc64_switch_to64(该进程) / 或让调度器切好 CR3。

// ==================== 给 syscall64 用 ====================
// 用户态指针安全校验：va..va+len 必须完全落在**用户窗口内、且已映射为用户页**。
// 返回 1 = 允许（ring0 可以安全读这块内存）；0 = 拒绝（越界/未映射/内核页）。
int user64_range_ok64(uint64_t va, uint64_t len);

// exit(2) 的落地实现：把当前 int 0x80 的中断帧改写成"回 ring0"的帧，
// 让 isr64_common 的出口 iretq 落到内核蹦床（见 usermode64.cpp 顶部说明）。
// 返回 1 = 已改写（不会正常返回用户态）；0 = 当前不在 ring3（调用方按普通返回处理）。
int user64_exit_to_kernel64(pt_regs64* r, uint64_t code);
// ==================== 给 task64 用：任务槽位回收（批次 B 的缺陷根治）====================
// 清掉**某个任务槽**的 ring3 状态：in_ring3 位 + 每任务保存区 g_user64_ctx64[slot]。
// 为什么必须由回收/强杀路径调用（真缺陷，不是补丁）：ring3 进程被 kill（SIGKILL/SIGTERM）时
//   不会从 user64_enter64 正常返回，"进 ring3 后清位"那三行根本没机会执行 —— 该槽的位就
//   永远留着；复用该槽的新任务会在 user64_enter_frame64 的自检上失败（reason=2），症状是
//   [USER64] enter FAILED reason=2。所以 task64 的 task_kill64 / task_drain_reap /
//   task_exit64 / task64_force_remove64 都要调它（见 kernel/task64.cpp 的调用点）。
// 打点：只在**确实清掉了脏位**时打一行，别的任务回收不打（避免刷屏）：
//   [USER64] slot release slot=<n> in_ring3=1 -> cleared
// 安装介质内核不链 task64.cpp，所以只有系统内核会调它；本函数本身两份内核都编得进去。
extern "C" void user64_slot_release64(int slot);

// ==================== UEFI CR3 实验的辅助接口（编译期开关，默认关）====================
// 见 kernel/proc64.cpp 的 proc64_uefi_cr3_experiment64() 与 docs/UEFI地址空间实验报告.md。
// 只有 -DPROC64_UEFI_CR3_EXPERIMENT=1 的构建里这两个函数才存在（默认构建里调用点也不编进去）。
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
// 1 = 允许 u64_walk64 写"固件只读"的页表页（每次写临时清 CR0.WP，写完立刻恢复）。
// ★ 只在实验路径里开、用完立刻关（窗口越短越好，理由见 usermode64.cpp 的说明）。
void user64_set_wp_kludge64(int on);
// 覆盖 user64_available64() 的缓存判定（把用户窗口手工挂好之后由 proc64 置 1）。
void user64_force_available64(int on);
#endif
// ==================== 给 syscall64 / elf64 用的页级原语 ====================
// 为什么导出这几个（而不是让加载器自己走页表）：页表走法（大页判断、中间层补 U/S、
// CR3 重载）与"用户窗口"的定义都在 usermode64.cpp 里，重复实现两份迟早会漂。
//
// 在用户窗口里分配/映射一个 4KB 页。alloc=1：没映射时分配物理页并**清零**；
// 已经映射时直接复用（只改权限位），**绝不重复分配**（否则会泄漏物理页）。
// 返回 1 = 成功（out_phys 可传 nullptr）；0 = 失败（VA 未页对齐/越出窗口/页池空/撞大页）。
int      user64_map_page64(uint64_t va, uint64_t leaf_flags, int alloc, uint64_t* out_phys);
// 只改**已存在**映射的叶子权限位（ELF 装载时先按 P|W|U 写内容、最后再收紧权限就用它）。
// 返回 1 = 成功；0 = 该 VA 没有映射（不新建）。
int      user64_remap_flags64(uint64_t va, uint64_t leaf_flags);
// 解除映射并返回原来的物理地址（0 = 本来就没映射）。调用方自己决定要不要 page_free_64。
uint64_t user64_unmap_page64(uint64_t va);
// 把新页表项投递到 TLB/分页结构缓存（重载 CR3）。批量改完后调一次。
void     user64_paging_sync64();
// 该 VA 是否已映射为 ring3 可访问的用户页（四级都 present+U/S 且不是大页）。
int      user64_page_is_user_ok64(uint64_t va);
// 读叶子 PTE 的**标志位**（0 = 没有映射；物理地址不外泄）。自检/调试用。
uint64_t user64_page_flags64(uint64_t va);
// ★ 本批（Linux 应用）：在用户窗口里找一个**连续 bytes 字节全未映射**的空闲区间（首适配）。
//   为什么要它：mmap 的 bump 分配器遇到"中间已经被映像/解释器占住"的地址只会浪费/撞车；
//   动态链接器（musl 的 map_library 用 MAP_PRIVATE 文件映射整块库）需要一块**连续**的虚地址。
//   hint = 期望起点（0 = 从 USER64_MMAP_VA64 起）；扫描上界 = USER64_LOADER_BIG_TOP_VA64
//   （DEV/SHM 窗下沿：那两段不许被 mmap/映像覆盖，见本文件上面的说明）。
//   返回 0 = 找不到（窗口里没有这么大的连续空洞）；否则返回页对齐的起点。
uint64_t user64_find_free64(uint64_t hint, uint64_t bytes);

// ==================== A1：用户态绘图（映射显存 + 提交区域）====================
// 把**指定物理页**映射成用户页（共享映射：显存/后备缓冲）。与 user64_map_page64 的区别：
//   * 物理页由调用方给（不分配、不回收），所以是"同一块物理内存两边都能写"的共享映射；
int user64_run_fbdemo64(const void* blob, uint32_t size);
// ★ A2：**C 版** fbdemo（user/apps/fbdemo.c）的入口 —— 与上面那条完全同一套流程
//   （关内核侧绘制 -> ring3 跑 -> 恢复），只有 blob 的代码页可写性不同（C 程序有 .data/.bss）。
//   两个版本的可观测行为逐条一致，见 user/apps/fbdemo.c 顶部的对照表。
int user64_run_fbdemo_capp64(const void* blob, uint32_t size);
// 返回 1 = 成功；0 = 参数非法（未页对齐/越出用户区/撞大页）或页表页不足。
int user64_map_phys_page64(uint64_t va, uint64_t phys, uint64_t leaf_flags);
// ★ v0.10.2（帧预算）：2 MiB 大页（PD 项 PS=1，不建 PT）。va/phys 都必须 2 MiB 对齐。
int user64_map_phys_2mb64(uint64_t va, uint64_t phys, uint64_t leaf_flags);
int user64_unmap_2mb64(uint64_t va);
// 跑"用户态绘图"演示（A1）：blob = user/fbdemo.asm 的平铺二进制（见 build64.sh）。
//   演示期间 fb_kernel_paint64(0)：**内核侧不再绘制/提交**（屏幕只由用户程序画），
//   无论用户程序是正常 exit 还是被 kill（回收路径）都会恢复。返回 user64_run_blob64 的值。
int user64_run_fbdemo64(const void* blob, uint32_t size);
