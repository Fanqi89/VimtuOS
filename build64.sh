#!/bin/bash
# build64.sh - VimtuOS 纯 64 位构建（安装介质 + 系统镜像载荷）
#
# 产出三样东西：
#   1) build64/kernel64.bin     安装介质的**安装程序**内核（-DVIMTU_INSTALLER_MEDIA）
#   2) build64/kernel64_os.bin  装进硬盘的**系统**内核（不带该宏 -> 走系统启动路径）
#   3) build64/system.img       系统镜像载荷（= 装进硬盘的完整磁盘映像；引导区 32,592 扇区 + 卷）
#      以及 vimtu64-64.img      安装介质：引导链 + 安装程序 + 载荷（system.img）
#      以及 vimtu64-64.iso      安装光盘（层级式目录，v0.5.6 起）：
#        /BOOT/CDISO.BIN（BIOS El Torito 桩）+ LOADER64.BIN + KERNEL64.BIN
#        /SYSTEM/SYSTEM.IMG（系统载荷） /EFI/BOOT/{BOOTX64.EFI,UEFI64.BIN}
#        /README.TXT /VERSION
#        引导链读回填的绝对 LBA（VMLD/VMKN/VMSY…），**不按文件名查找** —— 所以目录层级
#        只影响构建期查找（tools/make_iso64.py 的 iso_find_path），不动引导。
#
# 镜像布局（必须与 kernel/memlayout64.h、boot/loader64.asm 三方一致）：
#   LBA 0            : boot.bin        （512B MBR）
#   LBA 1..64         : loader64.bin    （实模式准备 + 进长模式 + 64 位 ATA 读内核）
#   LBA 65..30784     : kernel*.bin     （★ v0.9.31：内核容量 **15MiB** = 30,720 扇区）
#   LBA 30785..32583 : 原始区（演示程序 / 中文字体 / 图标包 blob，1,799 扇区 = 920,911 B）
#   LBA 32584..32647 : 设置持久化保留区（64 扇区 = 32KB，裸盘降级槽）
#   ---- 以上 32,592 扇区 = "引导区整块 + 裸槽"；system.img = 这 32,592 扇区 + 卷 ----
#   ★ 原始区为什么在**内核容量之外**：老布局把它塞在内核区里（LBA 6208 起），于是
#     内核预算 = (原始区起点 - 9) * 512 —— blob 一多就把内核挤小。15MiB 是对用户的
#     整数承诺，不能拿去养 blob；现在内核对原始区只认一个 LBA（DEMO64_RAW_LBA 现读）。
#   ★ 安装程序把这个映像写到目标盘后，还会在目标盘**盘尾**再建一个 48MB 的 FAT32 ESP
#     （EFI/BOOT/BOOTX64.EFI + UEFI64.BIN + KERNEL64.BIN）与盘尾备份 GPT ——
#     这样"装好的盘"在 UEFI 与 BIOS 下都能启动（见 kernel/fat64.cpp、kernel/part64.cpp）。
#     KERNEL64.BIN 的字节**直接读目标盘引导区整块（LBA 65..32583，15MB）**，
#     不内嵌进安装程序内核（省它的体积预算；安装程序内核另有 4MiB 上限，见下）。
#   LBA 8192         : 载荷头（magic "VIMTUPAY" + 载荷扇区数 + 载荷 LBA）
#   LBA 8193..       : 载荷本体（system.img 的副本，长度按真实文件大小回填）
set -e

cd "$(dirname "$0")"
export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"

CXX="clang++ --target=x86_64-elf"
LD=ld.lld
LLDLINK=lld-link
EFI_CC=clang                   # UEFI 应用用 C 编译（clang++ 会把 .c 当 C++）
PY="${PYTHON:-python}"
OBJCOPY=objcopy.exe
NASM=nasm

BUILD=build64                  # 64 位构建对象目录
RES=build                      # 资源中间产物目录（字体/图标/logo 由 _*.py 生成到这里）
IMG=vimtu64-64.img
# ★ v0.9.32：Stage 1（MBR）现在读 **64 扇区（32 KB）** 的 Stage 2，所以内核起点 = 1 + 64 = 65。
#   三处必须一致：本行、boot/boot.asm 的 LOADER_SECTORS、kernel/memlayout64.h 的 ML64_LOADER_SECTORS。
LOADER_SECTORS=64
KERNEL_LBA=$((1 + LOADER_SECTORS))                       # 65
# ★ v0.9.31：内核容量 4MB -> **15MiB（30,720 扇区）**。三处必须一致：本行、
#   boot/loader64.asm 的 KERNEL_SECTORS、kernel/memlayout64.h 的 ML64_KERNEL_SECTORS。
#   注意这是**容量闸门**，loader 实际只读内核真实大小（构建期回填，见下面 loader_patch）。
KERNEL_SECTORS=30720
RAW_LBA=$((KERNEL_LBA + KERNEL_SECTORS))                 # 30,729 = 原始区起点
RAW_SECTORS=1799                                         # 原始区预留（= memlayout64.h 的 ML64_RAW_SECTORS）
STORE_SECTORS=64
PAYLOAD_LBA=8192               # 载荷头所在 LBA（安装程序按这个值找载荷）
SYS_SECTORS=$((RAW_LBA + RAW_SECTORS + STORE_SECTORS))   # 32,592 = 引导区整块 + 裸槽
# ★ v0.10.9【动态智能镜像】上面这个 SYS_SECTORS 只是"引导区整块 + 裸槽"的**初始**尺寸。
#   卷的最终容量不再固定：tools/make_shellvol.py 的 Volume 在装不下时自动扩容（_grow），
#   build_disk() 写完再按真实内容收口（compact_volume/trim，1 MiB 对齐）。
#   于是 sysdisk.img / system.img / ISO 的大小 = 32,584 + 真实卷扇区数 ——
#   "打进去了多少文件，镜像就自动生成多大"（旧实现恒定 24,759 扇区 = 12.09 MiB）。
#   收口带逐文件 CRC 自证（前后字节不一致直接抛错，绝不让静默损坏过关）。
IMAGE_SECTORS=$((PAYLOAD_LBA + 1 + SYS_SECTORS))         # 安装介质大小（载荷并入后会再算一次）
# 安装介质里 /BOOT/KERNEL64.BIN（= 安装程序内核 kernel64.bin）的补零上限：
#   cdiso 的硬盘/U 盘路径按这个字节数把内核搬进 0x100000，ISO 也按它补零。
#   ★ 这是**安装程序内核**的上限，与系统内核的 15MiB 容量无关，别混。
KERNEL_MEDIA_MAX_BYTES=$((4 * 1024 * 1024))

# 安装程序内核的编译标志（多两个宏：它要跑安装界面，并知道载荷在哪）
CXXFLAGS="-target x86_64-elf -ffreestanding -nostdlib -fno-stack-protector -fno-pic -fno-pie \
 -fno-builtin -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-threadsafe-statics \
 -fno-asynchronous-unwind-tables -fno-unwind-tables \
 -mno-red-zone -mcmodel=kernel -mno-sse -mno-sse2 -mno-mmx -mno-avx \
 -Wall -Wextra -std=c++17 -O2"
# ★ 一次性实测钩子（默认空，不影响任何既有构建）：
#   批次 C 要实测"UEFI（固件页表）下运行期 mov cr3 到底行不行"，那次构建需要
#   -DPROC64_UEFI_CR3_EXPERIMENT=1。用法：VIMTU_EXTRA_CXXFLAGS=-DPROC64_UEFI_CR3_EXPERIMENT=1 bash build64.sh
# ★ 版本号**唯一真源**（发布时只改这一行）：编译期宏 VIMTUOS_VERSION_STR 进两份内核，
#   设置页"关于"（kernel/settings64.cpp）与串口打点都从这里取值（未定义时内核打 unknown）。
# ★ 唯一真源护栏（v0.5.8 实测踩过）：这里**只能有一个** VIMTUOS_VERSION 定义。曾经因为编辑
#   插行把旧版本号留在下面，后定义的 0.5.6 覆盖了 0.5.8 —— 内核串、设置页"关于"、ISO 的
#   /VERSION 全都跟着错，而且构建照样 EXIT=0。下面这条断言让"多写一行"立刻构建失败。
# ★ v0.14.0：**应用商店终极重构 + 记事本 + 开始菜单启动修复**。① 落盘索引 /var/lib/vpm/index/vpm.db
#   （64 B 头 + 定长 200 B 记录，格式真源 user/vpm/vp_idx.h）取代 VP_MAX_PKGS=4096 与 StPkg p[64] 两道
#   静态上限：update 流式解析落盘（stanza 正文不驻留），商店用 pread 按偏移只读一页（24 条），搜索走
#   落盘流式扫描（只返回前 N 条）；② 首次全量 / 后续条件请求（If-None-Match / If-Modified-Since）+ 304
#   分支，拉完无论 full/delta/unchanged 都重建索引并强制重载第 1 页重绘；③ 商店改 Win10 风格 216x112
#   卡片网格（724 宽算 3 列 x 3 行），滚动走自家 shm 条带搬运 + 只脏新露出条带（杜绝整窗 damage）；
#   ④ 文本文件双击从"只读预览"升级为**内核内记事本**（kernel/notepad64.cpp：caret/UTF-8 边界插入删除/
#   Ctrl+S 分块保存/新建）；⑤ 开始菜单/Dock/桌面图标补 argv 通道（app_launch_exec_argv64），
#   /bin/viewer 无文件名时进 /Pictures 浏览模式 —— 修"图片查看器从开始菜单点不开"。
# ★ v0.14.1：**真实图标 + 窗口自适应网格 + 浏览器装载反馈/启动偶发**（0.14.0 从未发版，这里只是把内部版本
#   推进一格以便区分产物；**不打 tag、不发 Release**）。① 落盘索引记录升到 v2（200→328 B，尾部 icon[128]），
#   读侧按头里的 rec_size 取偏移并兼容 v1（icon 视为空）；商店侧新增 stb_image 解码（共享编译单元
#   user/lib/stb_image_impl64.c）+ 图标缓存 + 位图 blit 原语，卡片显示**软件自带真图标**（取不到才回退色块）；
#   ② 共享内存/surface 像素上限 2 MiB(524288 px) → 4 MiB(1048576 px)（SHM 单槽仍 2 MiB，4 MiB 对象占连续
#   2 槽；映射窗 8 MiB），新增 35 号 wl_surface_resize + WL64_EV_RESIZE64(type=8)，商店按窗口宽度动态算
#   3→4→5 列（网格公式从编译期宏改成运行时）；③ ELF 装载补 map/copy/bss/total 毫秒分段 + appload 四段计时
#   + 装载期「正在启动 …」面板与转圈指针（点应用后不再零反馈）；④ frame probe 白名单 KPTI 共享入口区
#   （旧判据只认内核高半区，把 6 GiB 里的合法内核帧判成坏帧直接 cli;hlt —— 这就是偶发启动失败）。
VIMTUOS_VERSION="0.14.1"   # ★ 本行**只认值**（0.14.1 = 唯一真源，说明块见下）；下面是 v0.13.1 的**历史摘要**，勿按注释取值 —— 历史摘要（v0.13.1）：底层 FHS 彻底规范化 + Linux 账号体系。① B1：内核 path_resolve_raw 中间段软链接展开（此前只跟最后一级）+ 宿主打包器 type=3（_rec_name 放行，否则 link 会被后置 packer 静默丢弃）+ /bin /sbin /lib /lib64 四条链接；② B2：九个标准目录（/usr/sbin /usr/local/* /var/log /var/cache /var/tmp /opt）+ /mpy /pexcorpus /Pictures /opt/vpm 迁到 /usr/share/vimtu 与 /var/lib/vpm + 别名表收口成单一真源 tools/vol_alias.py（原来手抄两份且已脱节）；③ B2d/B3：/System -> /usr/share/vimtu、/apps -> /usr/share/applications（含 explorer 与 vfs tree 的 symlink->dir 语义修复）；④ B7：sha512crypt($6$) 真实现（openssl 11 组向量逐字节对拍）+ /etc/passwd|shadow|group 只写镜像双写 + XDG 八件套（运行期/构建期/安装期）+ 安装时按真实分区大小扩容（part_volume_grow64 此前只认 v3/v4/v5，v6 被静默跳过导致装完卷停在 25.66 MiB；同时补 type=3 与 t_ind 的块号重定位）
#   沿用自 v0.10.2 的启动加固（仅作说明）：真机加固（UEFI 载荷按真实大小读 + 屏幕报错 + MMIO BAR>=4GiB 闸门） + 桌面帧预算（热路径打点预算 + 2 MiB 大页映射 / shm 与帧缓冲 + 60 Hz 帧节拍）
#   根因：同一块盘上的两条命令会重叠（命令列表 slot0 / 命令表 / DMA 暂存页池 g_dma[16] 全驱动共享），
#   后果是**静默坏读**（ELF 魔数坏读、VFS BAD block、/etc/r3drv.conf 读错）与端口互相重启，
#   重启延迟 4860~4896 ms（crash=1）/ 7244 ms（崩溃探针）。修法：让出式可重入有界锁 Ahci64IoSpan，
#   五个 entry point 全部进临界区。验收：tests/drv64_test.py 54/54（新增坏读/超时零容忍判据）、
#   lat_ms 480~540、崩溃重启探针 10/10、磁盘 I/O 回归 7 项全绿
#     小版本 +1（0.4.3 -> 0.4.4），大版本进位（0.4.3 -> 0.5.0）。历史 `-betaN` 标签保留不动（不发新包）。
# ★ 本批（演示程序搬进系统卷）：内嵌的演示程序 blob（约 145 KB）全部搬出内核二进制 ——
#   交付 = 系统卷里的文件（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；
#   空夹具盘由构建期"原始区"（build64/demo64_raw.bin，写进 system.img 的 LBA 7497 起）兜底。
[ "$(grep -c '^VIMTUOS_VERSION=' "$0")" -eq 1 ] || {
  echo "ERROR: VIMTUOS_VERSION 在本脚本里定义了多次（唯一真源被覆盖，内核版本串会错）" >&2; exit 1; }
#   内核二进制里只剩路径/偏移/长度表（kernel/demo64.h），本文件末尾有 64B 探针断言。
CXXFLAGS="$CXXFLAGS -DVIMTUOS_VERSION_STR=\"$VIMTUOS_VERSION\""
CXXFLAGS="$CXXFLAGS ${VIMTU_EXTRA_CXXFLAGS:-}"
#
# ★ A2：跑哪个 fbdemo —— 默认 **C 版**（user/apps/fbdemo.c，用我们自己的最小 libc 写），
#   VIMTU_USER_FBDEMO=asm 时切回 A1 的汇编版（user/fbdemo.asm）。两个版本的可观测行为
#   （串口打点 + 画的东西 + 越界/夹取判据）逐条一致，见 user/apps/fbdemo.c 顶部的对照表；
#   这里只是一个编译期宏，内核侧的选择写在 kernel/kernel64.cpp 的 VIMTU_USER_FBDEMO_ASM 分支里。
if [ "${VIMTU_USER_FBDEMO:-c}" = "asm" ]; then
    CXXFLAGS="$CXXFLAGS -DVIMTU_USER_FBDEMO_ASM=1"
else
    CXXFLAGS="$CXXFLAGS -DVIMTU_USER_FBDEMO_ASM=0"
fi
CXXFLAGS_INSTALLER="$CXXFLAGS -DVIMTU_INSTALLER_MEDIA=1 -DVIMTU_PAYLOAD_LBA=$PAYLOAD_LBA -DVIMTU_KBD_TRACE=1"

# 两套源文件清单：
#   核心 = 平台层 + 图形 + 输入 + 用户态/系统调用地基（安装介质与装好的系统都要；
#          usermode64/syscall64 进两份内核：x86_64.cpp 的 int 0x80 分发必须能链接，
#          "进 ring3 跑用户程序"只在系统内核里调用，见 kernel64.cpp 的 os_boot_path）
#   安装 = 核心 + ATA 驱动 + 分区/安装引擎 + 安装界面
#   ★ item 5a / item 6：ahci64.cpp（AHCI/SATA 驱动）+ nvme64.cpp（NVMe 驱动）+ hwui64.cpp
#     （屏幕硬件检查报告）也进 CORE —— 两份内核都要：安装程序要能看见 SATA/NVMe 盘，
#     系统内核的 VFS/store 也要能（驱动器号 8.. / 16.. 分派），
#     而硬件检查报告在安装介质与装好的系统里都是"没有串口时唯一的诊断画面"。
SRCS_CORE="kernel/rand64.cpp kernel/flock64.cpp kernel/kernel64.cpp kernel/console64.cpp kernel/x86_64.cpp kernel/fb.cpp kernel/font.cpp kernel/input.cpp kernel/input64.cpp kernel/mem64.cpp kernel/hwinfo64.cpp kernel/acpi64.cpp kernel/edid64.cpp kernel/sysfs64.cpp kernel/display64.cpp kernel/fd64.cpp kernel/usermode64.cpp kernel/syscall64.cpp kernel/ahci64.cpp kernel/nvme64.cpp kernel/hwui64.cpp kernel/drive64.cpp kernel/fat64.cpp kernel/fs64.cpp kernel/iso9660_64.cpp kernel/sig64.cpp kernel/virtio_gpu64.cpp"
#
# ★ v0.12.20（工程三 · apt 底层第 1 批）：kernel/flock64.cpp = 文件锁（flock(73) +
#   fcntl(72) 的 F_GETLK/F_SETLK/F_SETLKW）。**必须进 SRCS_CORE**：kernel/syscall64.cpp
#   （也在 CORE 里）对它的是强引用 —— 安装介质内核同样要能链接。
#   它只依赖 fd64（同名进 CORE）+ debug64/x86_64，进程 pid 与 task_sleep 都是弱引用。
# ★ 本批（用户态设备映射）：kernel/pci64.cpp = PCI 配置空间 + BAR 解码（pci_map_bar(48) 的底层）。
#   进 **SRCS_CORE** 的理由：kernel/syscall64.cpp（也在 CORE 里）对它的是**强引用**，
#   两份内核都必须在链接行里能解析到它；它只有"配置空间读写 + BAR 解码"这一小块，
#   安装介质内核里不会被调用（那边没有 ring3），代价 ~1.5 KB。
SRCS_CORE="$SRCS_CORE kernel/pci64.cpp"
# ★ v0.13.1 B7：sha512crypt（$6$）。**必须进 SRCS_CORE** —— SRCS_OS 是 "$SRCS_CORE …" 的超集，
#   所以加这一处两套内核都会编：系统内核（userdb64 写 /etc/shadow）与安装程序内核（setup64 装机时就写）。
SRCS_CORE="$SRCS_CORE kernel/sha512_64.cpp kernel/crypt_sha512_64.cpp"
# ★ v0.11.9：kernel/kpti64.cpp = KPTI（共享入口区 + 门重定向 + 双 PML4 配对 + 自检）。
#   进 SRCS_CORE（两份内核都编）：kernel/x86_64.cpp（也在 CORE）的门安装/出口指针/TSS.rsp0
#   都要问它；安装介质里它自己按 reason=installer-media 整层不启用（不映射、不改门）。
SRCS_CORE="$SRCS_CORE kernel/kpti64.cpp"
#
# ★ 本批（任务/进程解耦 + clone 线程 + 真 futex）：
#   kernel/mt64.cpp    = clone(CLONE_VM|CLONE_THREAD) **真线程** + 线程退出 + exit_group；
#   kernel/futex64.cpp = 真 futex 等待队列（FUTEX_WAIT/FUTEX_WAKE，键 = (pid,uaddr)）。
#   为什么进 **SRCS_CORE**：kernel/syscall64.cpp（也在 CORE 里）对它们是**强引用**（头文件即唯一
#   真源，不用手写弱声明 —— 手写链接名写错就是静默失效）。两份内核都必须能在链接行里解析到；
#   安装介质那一份编成 `#ifndef VIMTU_INSTALLER_MEDIA` 的空实现（返回 -ENOSYS / 0），因为那里
#   没有 task64/proc64/调度器，futex 与线程都无从落地。代价约 6 KiB BSS（futex 表）+ 几百字节代码。
SRCS_CORE="$SRCS_CORE kernel/mt64.cpp kernel/futex64.cpp"
#  ★ 驱动线 3：kernel/virtio_gpu64.cpp（现代 virtio-gpu 2D：resource/scanout/TRANSFER_TO_HOST_2D）
#    进 CORE：**两份内核都要**（kernel/fb.cpp 的"上屏后端选择"引用它 —— 系统内核的桌面与
#    安装介质的向导画面都走同一条 fb 提交路径；没有 virtio-gpu 设备时它只打一行 not found，
#    软件 LFB 路径的行为**完全不变**）。
#  ★ 批次 N：console64.cpp = 开机滚屏引导控制台（启动日志环形缓冲 + 回放 + dmesg）。
#    进 CORE：安装介质与系统**两份内核都要**屏上跑一遍启动日志（安装介质走向导前、系统走桌面前）。
SRCS_INSTALLER="$SRCS_CORE kernel/part64.cpp kernel/setup64.cpp kernel/vfs64.cpp"
# 桌面外壳 + 应用：**只编进系统内核**（安装介质走向导，不带桌面，省 4MB 内核区空间）
#   注意：这几个文件依赖 kernel/gui64.cpp 提供的外壳实现，任何新增应用都要同时加进这里。
SRCS_DESKTOP="kernel/gui64.cpp kernel/explorer64.cpp kernel/calc64.cpp kernel/mines64.cpp \
 kernel/terminal64.cpp kernel/settings64.cpp kernel/taskmgr64.cpp"
# ★ 本批（Windows 11 现代外观）：theme64（设计 Token 唯一真源 + 主题表 + 减少动画开关）/
#   gfx64（圆角 + 双层阴影 + 毛玻璃缓存 + 渐变 + 壁纸 6 种适应模式）/ img64（PNG/BMP 解码：
#   壁纸/头像/开始图标优先从 VimtuFS2 读）。三者都是 gui64 的依赖，**只进系统内核**
#   （安装介质不带桌面，保持它的 4MB 预算不被这些新增代码吃掉）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/theme64.cpp kernel/gfx64.cpp kernel/img64.cpp"
#  ★ 本批（P1c：锁屏 / 登录 / 多用户骨架）：locklogin64（锁屏 + 登录界面 + 密码框 + 多用户选择）
#   与 userdb64（用户表 / 加盐哈希 / /etc/users.db 持久化 / 会话身份）依赖 theme64/gfx64/img64 +
#   config64/vfs64，**只进系统内核** —— 安装介质不链它们，所以安装向导不会出现锁屏。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/locklogin64.cpp kernel/userdb64.cpp"
#  ★ 本批（P2：开始菜单 + 四个二级弹窗 + 设备插拔通知）：startmenu64（开始菜单/搜索/固定网格/状态区/电源菜单
#   + P2 UI 工具箱：混合圆角/亚克力/线性图标）与 panels64（通知/声音/网络/日历 + 通知列表 + 设备 toast）。
#   **只进系统内核**（安装介质没有桌面外壳，保持它的 4MB 预算不被这批代码吃掉）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/startmenu64.cpp kernel/panels64.cpp"
# ★ v0.8.0：dockmenu64 = Dock/开始菜单图标的右键上下文菜单（**只进系统内核**）
SRCS_DESKTOP="$SRCS_DESKTOP kernel/dockmenu64.cpp"
# ★ 本批（真图标）：kernel/icons64.cpp = 统一图标层（读系统镜像里的外置图标包 -> img64 解码 -> 缓存
#   -> 按主题 palette 着色上屏；取不到就回落既有程序化绘制）。**只进系统内核**（安装介质不带桌面）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/icons64.cpp"
#  ★ v0.11.6：kernel/trash64.cpp = 文件回收站（/Recycle + 同卷改名 + 元数据；explorer 的删除语义）。
#   只进系统内核（安装介质没有资源管理器，也就不需要回收站）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/trash64.cpp"
#  ★ v0.11.7：kernel/deskdir64.cpp = 桌面 = 真实文件夹（<home>/Desktop 的列目录 / 真移动 / 真回收站）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/deskdir64.cpp"

#  ★ v0.14.0：kernel/notepad64.cpp = **内核内记事本**（文本文件双击即可编辑 + Ctrl+S 保存 + 新建）。
#   为什么进内核而不是 ring3：文本预览本来就是内核窗口（explorer64 的 exp_open_preview），
#   升级成可编辑只需要在同一窗口上加 caret 与保存，不需要新的一套 ring3 GUI 绑定。
#   只进系统内核（安装介质没有资源管理器，也就不需要记事本）。预览本体保留作回退路径。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/notepad64.cpp"
#  ★ 第二十二批：kernel/vimtufiles64.cpp = taskmgr 的 4 组**只读**合成文件渲染器
#    （/proc/vimtu/tasks | proc<i> | meminfo | sysinfo）。只进系统内核：
#    安装介质既没有 taskmgr、也没有 proc64/task64 的进程/任务表（那些符号在那里是 0）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/vimtufiles64.cpp"
#  ★ v0.11.8：kernel/iso64.cpp = ring3 真隔离层（CR0.WP + CR4.SMEP + 地址空间审计/自检）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/iso64.cpp"
#   ★ v0.7.4（P2 第三批）：sock64 = Linux socket 层（AF_INET，TCP 客户端 + UDP），只进系统内核
SRCS_DESKTOP="$SRCS_DESKTOP kernel/sock64.cpp"
#  ★ 本批（P5：桌面交互细节）：desktopops64（桌面右键菜单 / 玻璃选择框 / 回收站 / 桌面图标集合，
#   以及设置页那一处最小入口的两个后端）。**只进系统内核**（安装介质没有桌面外壳）。
SRCS_DESKTOP="$SRCS_DESKTOP kernel/desktopops64.cpp"
#   sysstate64 = 运行状态机 + 模块注册表 + 健康 + ring log（terminal 的 state/health/syslog）
#   config64   = 类型化配置 KV，落在 store64（VimtuFS2 的 /store.a|b，真落盘）
#   session64  = 会话/应用内容策略（关窗清状态、退出保存、启动恢复）
#   preload64  = 字形预光栅化 + 图标预缩放（batch A 后半；gui64 的图标缓存 + font 的 prewarm 原语）
#   update64   = 标记文件 -> 应用动作 -> store/ring log/自动重启（不是真"升级包"，见 update64.h）
SRCS_SYS="kernel/sysstate64.cpp kernel/config64.cpp kernel/session64.cpp kernel/panic64.cpp kernel/preload64.cpp kernel/update64.cpp"
# ★ 批次 C：kernel/proc64.cpp（进程/地址空间）只进系统内核 —— 它依赖 task64/elf64/vfs64。
# ★ P9：kernel/netraw64.cpp（原始帧收发 ABI 53 的落点）**只进系统内核** —— 它用的是 e1000_64
#   既有的收发；安装介质内核没有网卡路径也不跑 ring3，syscall64.cpp 对它用弱引用（那里返回 -1
#   并打 [SYSCALL] deny）。netraw64.cpp 与 net64.cpp 一样排在这里（不进 SRCS_CORE）。
SRCS_OS="$SRCS_CORE $SRCS_DESKTOP $SRCS_SYS kernel/fontcfg64.cpp kernel/task64.cpp kernel/vfs64.cpp kernel/store64.cpp kernel/ata64.cpp kernel/app64.cpp kernel/elf64.cpp kernel/proc64.cpp kernel/e1000_64.cpp kernel/net64.cpp kernel/netraw64.cpp kernel/apic64.cpp kernel/smp64.cpp kernel/usb64.cpp kernel/xhci64.cpp kernel/ehci64.cpp kernel/hda64.cpp kernel/wl64.cpp"
# ★ v0.9.33：kernel/r3drv64.cpp = **ring3 驱动框架**（注册表 / 零拷贝共享环 / 监督重启 / 按类型路由）。
#   为什么只进 SRCS_OS 而不进 SRCS_CORE：它用 proc64（进程/共享内存）—— 安装介质内核没有进程与
#   地址空间隔离，链接它会缺符号（同 hda64/net64 的理由）。syscall64.cpp 里对应 case 也有
#   `#ifndef VIMTU_INSTALLER_MEDIA` 守着，两套内核各编各的。
SRCS_OS="$SRCS_OS kernel/r3drv64.cpp"
# ★ v0.9.40：kernel/ext4vol64.cpp = 内核侧的 ext4 **只读客户端**（走 ring3 服务的反向 RPC）。
#   同样只进 SRCS_OS：它用 proc64 的 shm_view / task64 的 yield，安装介质内核没有这些。
SRCS_OS="$SRCS_OS kernel/ext4vol64.cpp"
# ★ v0.9.4：kernel/gpu64.cpp = 通用 GPU 层（P1：显示类 PCI 枚举 + 厂商识别 + BAR 窗口 + 命令寄存器
#   + 三家只读身份探测 + [GPU] 报告）。**只进系统内核** —— 安装介质只是一块装盘向导界面，
#   不需要 GPU 报告；加在 SRCS_OS 而不是 SRCS_CORE，省它那 4MB 预算里的几百字节。
SRCS_OS="$SRCS_OS kernel/gpu64.cpp"
# ★ v0.9.8：kernel/intel_gpu64.cpp = P3 Intel 核显**初步**驱动（认卡 + BAR2/GTT 只读采样）。
#   同样**只进系统内核**（安装介质不需要它）。必须在 gpu64.cpp 之后加：gpu64.cpp 调
#   intel64_probe64()/intel64_selftest64()，两个文件一起进出，不能只加一个。
SRCS_OS="$SRCS_OS kernel/intel_gpu64.cpp"
# ★ v0.9.17：kernel/vgpu3d64.cpp = virtio-gpu 的 **3D（virgl）通路**自检（capset + ctx +
#   RESOURCE_CREATE_3D + SUBMIT_3D + TRANSFER_FROM_HOST_3D + 逐像素核对）。只进系统内核；
#   virtio_gpu64.cpp（SRCS_CORE，两份内核都有）对 vgpu3d_selftest64 用**弱引用**，安装内核跳过。
SRCS_OS="$SRCS_OS kernel/vgpu3d64.cpp"
# ★ v0.9.18：kernel/vmware64.cpp = VMware SVGA II 的**只读**能力探测（含 3D 能力位）。
#   gpu64.cpp 在 vendor==0x15AD 时调它；只进系统内核。
SRCS_OS="$SRCS_OS kernel/vmware64.cpp"
# ★ v0.9.12：kernel/drm64.cpp（DRM/KMS + evdev 内核门面）**只进系统内核** —— 它要用
#   proc64 的进程/页表（把 dumb buffer 的物理页挂进调用方地址空间）、fb 的后备缓冲物理页与
#   vgpu64_blit64（混合呈现的 GPU 传输路径）；安装介质里这些全都没有。两份内核的 syscall64/fd64
#   对 drm64_ioctl64/evdev64_* 用弱引用，安装内核那侧落到 kernel/gpu64_stub64.cpp 的空实现
#   （一律 -ENOTTY/-ENOSYS，不假装成功）。
SRCS_OS="$SRCS_OS kernel/drm64.cpp"
# ★ A5：kernel/wl64.cpp（Wayland 基础骨架：surface/commit/seat + 最小合成器）**只进系统内核** ——
#   它要用 proc64 的 shm 对象表（读共享缓冲的物理页）与 fb 的提交路径；安装介质内核不链它，
#   syscall64.cpp 对 15..21 号用弱引用（那里返回 -1 并打 [SYSCALL] deny，不假装成功）。
# ★ A4-5：kernel/sig64.cpp（信号投递）在 **SRCS_CORE** 里加（见上面那行）—— 两份内核都要链它：
#   syscall64.cpp 的 13/14/15 号是**强引用**它（安装介质内核没有进程表，sig64 内部对 proc64 的访问
#   全部是弱引用 + 判空 -> 那时它只做参数校验，如实不投递，绝不假装成功）。
# elf64.cpp = ELF64 加载器：**只进系统内核**（安装介质不需要它；它内嵌的 hello.elf 是系统程序）
# apic64.cpp = LAPIC + IOAPIC 接管中断路由：**只进系统内核**（安装链保持纯 8259 PIC，
#   避免影响安装介质内核的字节级断言；x86_64.cpp 对它的 EOI/掩码分派用 weak 引用，不链也不报错）

# ==================== ★ A2：可选目标 `--user <name>` ====================
# 只编一个用户态 C 程序（user/apps/<name>.c）然后退出 —— 不进整个内核构建（省几分钟）。
# 等价入口：bash user/build_user.sh <name>（同一个脚本；这里只是从 build64.sh 也能直接调）。
# 产出（固定在 build64/）：build64/user_<name>.elf（静态 ELF64）+ build64/user_<name>.bin（平铺 blob）。
if [ "${1:-}" = "--user" ]; then
    shift
    if [ -z "${1:-}" ]; then
        echo "用法：bash build64.sh --user <name>   （name = user/apps/<name>.c 的文件名主体）" >&2
        exit 2
    fi
    mkdir -p "$BUILD"
    bash user/build_user.sh "$1" "$BUILD"
    exit $?
fi

echo "==> 清理 $BUILD"
# ★ 占用容忍（本批实测踩到）：别的验收脚本可能在 build64/ 里留着一个正在被 QEMU/测试进程
#   占用的镜像（例如 gzip_test.img）。`set -e` 下 rm 的非零返回会**直接中断整个构建** ——
#   而构建产物全是按路径覆盖写的，残留一个测试镜像不影响内核/镜像产出。这里重试 + 如实警告，
#   绝不让"一个被占用的测试镜像"变成"整个构建失败"。
for _i in 1 2 3 4 5; do
    rm -rf "$BUILD" 2>/dev/null && break
    echo "    [warn] $BUILD 里有文件被占用（第 $_i 次），3 秒后重试"
    sleep 3
done
rm -rf "$BUILD" 2>/dev/null || echo "    [warn] $BUILD 未能完全清空（有文件被占用）；继续构建（产物按路径覆盖写）"
mkdir -p "$BUILD" "$BUILD/os" "$RES"   # $RES：资源脚本（_*.py）会往这里写字体/图标，必须先建好

echo "==> 编译引导扇区（MBR）与 64 位 loader"
$NASM -f bin boot/boot.asm -o "$BUILD/boot.bin"
$NASM -f bin -O2 -i boot/ boot/loader64.asm -o "$BUILD/loader64.bin"
$NASM -f bin -O2 boot/cdiso.asm    -o "$BUILD/cdiso.bin"
$NASM -f bin -O2 boot/hybrid_mbr.asm -o "$BUILD/hybrid_mbr.bin"   # 写进 ISO 第 0 扇区（U 盘/硬盘引导）
echo "==> 编译 UEFI 引导（两段式：极小 PE 桩 + 平铺长模式引导器）"
# 见 build_uefi.sh 的说明：EDK2 的 PE 加载器会拒绝我们那个 ~8KB 的 PE（头/段/重定位/选项都合规，
# 但 UEFI Shell 报 "is not an image"；同工具链的 1.5–2.5KB 小 PE 能正常加载）。所以：
#   BOOTX64.EFI  = 只做 EFI 交互的极小 PE 桩（自研 PE32+，不用 gnu-efi）
#   UEFI64.BIN   = 我们的引导逻辑，平铺长模式二进制（链接在 0x800000，绕过所有 PE 校验）
bash build_uefi.sh "$BUILD"

echo "==> 内嵌 UEFI 引导字节（安装完成时写进目标盘 ESP；只进**安装程序**内核）"
# 目的：安装程序在目标盘上建 ESP 时，要把 BOOTX64.EFI / UEFI64.BIN 原样写进 FAT32 卷。
# 符号名由 objcopy 按输入路径生成（从仓库根执行才稳定）：_binary_build64_BOOTX64_EFI_start 等。
# ★ 系统内核不需要这两个字节（装好的盘上 ESP 不再变动），别把它链进系统内核省体积。
$OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 "$BUILD/BOOTX64.EFI" "$BUILD/bootx64_efi.o"
$OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 "$BUILD/UEFI64.BIN" "$BUILD/uefi64_bin.o"
echo "    内嵌：BOOTX64.EFI=$(stat -c%s "$BUILD/BOOTX64.EFI") B  UEFI64.BIN=$(stat -c%s "$BUILD/UEFI64.BIN") B"
echo "==> 编译内核汇编"
$NASM -f elf64 kernel/entry64.asm    -o "$BUILD/entry64.o"
$NASM -f elf64 kernel/isr_stubs64.asm -o "$BUILD/isr_stubs64.o"
$NASM -f elf64 kernel/switch64.asm   -o "$BUILD/switch64.o"
# syscall 指令入口（LSTAR 指向它）：两份内核都要链（syscall64.cpp 在 SRCS_CORE 里引用它）
$NASM -f elf64 kernel/syscall_entry64.asm -o "$BUILD/syscall_entry64.o"
# ★ v0.11.9：KPTI 共享入口区（固定 VA 0x140000000 的蹦床/栈/GDT-TSS 副本/向量偏移表）。
#   两份内核都链它：isr_stubs64.asm 的公共出口要跳它（默认跳的是本文件里的原位出口）。
$NASM -f elf64 kernel/kpti_blob64.asm -o "$BUILD/kpti_blob64.o"

echo "==> 准备资源（字体 / logo / 图标；生成脚本产物落在 build/，两份内核都要嵌）"
"$PY" _otf2ttf.py
# 顺序有讲究：face 1（中文）先建，_subset_fonts.py 才能按"前三个面的**产物**实际覆盖"算出
# 兜底面（face 3）的码点集合 —— 见 _subset_fonts.py 的 fallback_chars()。
"$PY" _subsetsimhei.py
"$PY" _subset_fonts.py
"$PY" _make_logo.py
"$PY" _make_icons.py
"$PY" _make_start_icon.py
cp build/font_bahnschrift.ttf build/font_simhei.ttf build/font_mono.ttf build/font_fallback.ttf "$BUILD/"
"$PY" tools/make_iconpack.py
# ★ 本批（开始按钮的**内置兜底**）：icon_start.bin（64x64 RGBA = 16,384 B）也搬走了，但"裸
#   system.img（没有 VimtuFS2 卷）"这条路径必须仍有一个**内置**兜底（tests/gui_modern64_test.py
#   的裸盘断言：`[DOCK64] start icon src=builtin:icon_start.bin … ok=1` + 该区域彩色像素 > 80）。
#   做法：构建期从 build/icon_start.bin 取 24x24 最近邻 mip（2,304 B）内嵌 —— Dock 显示 46px、
#   老接口显示 24px（START_ICON_DISP），24x24 的 mip 在两条路径上都够用，且只占 2.3 KB。
"$PY" - "build/icon_start.bin" "build/icon_start_mini.bin" <<'PYMINI'
import sys
src = open(sys.argv[1], "rb").read()
SW = SH = 64
assert len(src) == SW * SH * 4, "icon_start.bin 不是 64x64 RGBA（实际 %d B）" % len(src)
N = 24
# 最近邻采样写成 sx = x*SW//N（**覆盖整张源图**）—— 不能写 x*(SW//N)：64/24 = 2，那样只取到左上
# 48x48 的一块（等于裁图），mip 会偏心。颜色保持原样（不混色），与 gui64 的 scale_rgba64 同一条公式。
sx_of = [x * SW // N for x in range(N)]
sy_of = [y * SH // N for y in range(N)]
dst = bytearray(N * N * 4)
for y in range(N):
    for x in range(N):
        o = ((sy_of[y] * SW) + sx_of[x]) * 4
        dst[(y * N + x) * 4:(y * N + x) * 4 + 4] = src[o:o + 4]
assert sx_of[0] == 0 and sy_of[0] == 0 and sx_of[N - 1] >= SW - 4 and sy_of[N - 1] >= SH - 4
assert len(dst) == N * N * 4
# 自检：mip 的每个像素都逐字节来自源图（同一公式），尺寸钉死
for y in range(N):
    for x in range(N):
        o = ((sy_of[y] * SW) + sx_of[x]) * 4
        assert dst[(y * N + x) * 4:(y * N + x) * 4 + 4] == src[o:o + 4]
open(sys.argv[2], "wb").write(bytes(dst))
print("    开始按钮内置兜底 mip：64x64(%d B) -> %dx%d(%d B)" % (len(src), N, N, len(dst)))
PYMINI
cp build/icon_start_mini.bin "$BUILD/icon_start_mini.bin"
# ★ 本批（资源外置）：这 5 份 raw 资源**不再内嵌进内核** —— 它们的去处是"构建期写进系统卷"
#   （见本文件后面的 tools/assets_pack_win.py 那一步），内核侧从 /etc/logo.bin 等 5 个文件里读。
#   所以这里**不**再把它们 cp 进 $BUILD/ 做 objcopy（留在 build/ 给打包脚本用）。
# ★ 本批：把**真文件 logo/kaisi.png 的原始字节**也嵌进系统内核（objcopy，符号 _binary_kaisi_png_*）——
#   启动期由 gui64 幂等装进 VimtuFS2 系统卷（/logo/kaisi.png + /kaisi.png），开始按钮从盘上读真图。
#   只进系统内核：安装介质不跑桌面，不需要它（省它的 4MB 预算）。
cp logo/kaisi.png "$BUILD/kaisi.png"
echo "    嵌入 logo/kaisi.png = $(stat -c%s logo/kaisi.png) 字节"

# ★ v0.13.1 B2：别名表唯一真源 -> kernel/vol_alias_gen.h（**必须早于任何内核源文件编译**）
#   表体不再是手抄的 kPathAlias[]（它已改成 #include "vol_alias_gen.h"）；真源只有 tools/vol_alias.py。
#   生成器内部先跑 vol_alias.verify()，不通过就抛异常、不写盘 —— 宁可不构建，也别生成错的表。
echo "==> 生成 kernel/vol_alias_gen.h（真源 tools/vol_alias.py）"
"$PY" tools/gen_vol_alias.py || exit 1

echo "==> 编译 64 位内核对象（两套：OS 与 安装程序）"
# ★ v0.9.28（体积闸门）：**vfs64.cpp 单独用 -Os**。
#   原因：它是全内核功能最多的翻译单元（v5 四个特性 + 旧卷兼容/迁移 + 五段自检），
#         实测 .text  -O2 = 184,692 B / -Os = 129,885 B（省 54,807 B），而内核体积是**硬**闸门
#         （内核实打实要装进原始区起点之前那段 LBA 里）。
#   为什么这个交换划算：vfs64 的每条热路径都被 ATA PIO 事务支配（QEMU TCG 下每次十几毫秒），
#         指令条数不是瓶颈；而多出来的 55 KB 是必须从别处（演示 blob / 中文字体）硬挤的。
#   两套内核用同一个开关（同一个翻译单元，体积口径保持一致）。
VFS64_OPTFLAGS="-Os"
echo "    [OS 内核]"
for src in $SRCS_OS; do
    base="$(basename "${src%.cpp}")"
    opt="$CXXFLAGS"
    if [ "$base" = "vfs64" ]; then opt="$CXXFLAGS $VFS64_OPTFLAGS"; fi
    $CXX -c "$src" -o "$BUILD/os/$base.o" $opt
    echo "      $src -> $BUILD/os/$base.o"
done
# --- 安装介质内核（跑安装程序）---
#   kernel/hda64_stub64.cpp = **安装程序内核**的音频 ABI 弱兜底（syscall64.cpp 两份内核共用，
#   而 hda64.cpp 只在系统内核那一遍编；见该文件头部注释）。weak 定义：以后谁把 hda64.o 也链进
#   安装程序内核，强定义直接覆盖，这个文件自动变死代码。
echo "    [安装程序内核]"
for src in $SRCS_CORE kernel/ata64.cpp kernel/part64.cpp kernel/setup64.cpp kernel/vfs64.cpp kernel/hda64_stub64.cpp kernel/gpu64_stub64.cpp; do
    base="$(basename "${src%.cpp}")"
    opt="$CXXFLAGS_INSTALLER"
    if [ "$base" = "vfs64" ]; then opt="$CXXFLAGS_INSTALLER $VFS64_OPTFLAGS"; fi
    $CXX -c "$src" -o "$BUILD/$base.o" $opt
    echo "      $src -> $BUILD/$base.o"
done

echo "==> 资源对象（objcopy -> elf64，两份内核共用同一批）"
# ★ 内核预算（A4-4）：四份**字体**改成"构建期 zlib -9 压缩 + 启动期内核解到 .bss"。
#   为什么不是"放卷里、启动期从卷读"：font_init() 在 kmain 的图形栈初始化里就要用，而系统卷要到
#   os_boot_path64() 才挂载；且验收夹具里有大量"无卷/空卷"盘（desktop64_test 直接引导 system.img；
#   musl64_test/dynlink64_test/ipc64_test/sh64_test 的卷里只有 shell）——卷里没有就没字会让这些
#   路径全变成豆腐块。压缩内嵌是行为等价的搬法（解出来就是同一份 TTF 字节，见 kernel/font.cpp）。
#   格式：font_<name>.z = 8B 未压缩长度（小端 u64）+ raw deflate（wbits=-15，无 zlib 头）。
#   实测：1,164,272 B -> 755,944 B（省 408,328 B；内核 4,037,328 -> 3,629,000 B）。
#   原始 .ttf 仍留在 build64/（fonts64_test 看 build/ 的产物；这里是同批拷贝），只作留档/许可核对。
"$PY" - "$BUILD" <<'PYFONTZ'
import os, struct, sys, zlib
b = sys.argv[1]
tot_raw = tot_pack = 0
for n in ("bahnschrift", "simhei", "mono", "fallback"):
    raw = open(os.path.join(b, "font_%s.ttf" % n), "rb").read()
    co = zlib.compressobj(9, zlib.DEFLATED, -15)          # raw deflate（无 zlib 头/adler32）
    z = co.compress(raw) + co.flush()
    packed = struct.pack("<Q", len(raw)) + z
    with open(os.path.join(b, "font_%s.z" % n), "wb") as f:
        f.write(packed)
    # 构建期自检：宿主 zlib 必须能把自己压出来的解回来（逐字节）
    back = zlib.decompressobj(-15).decompress(z)
    assert back == raw, "字体压缩往返自检失败：font_%s" % n
    tot_raw += len(raw); tot_pack += len(packed)
    print("    字体 %-12s %8d B -> %8d B（deflate -9 + 8B 长度头）" % (n, len(raw), len(packed)))
print("    字体合计：%d B -> %d B（省 %d B；内核里只留压缩形态，解压缓冲在 .bss）"
      % (tot_raw, tot_pack, tot_raw - tot_pack))
PYFONTZ
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 font_bahnschrift.z font_bahnschrift_z.o)
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 font_simhei.z font_simhei_z.o)
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 font_mono.z font_mono_z.o)
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 font_fallback.z font_fallback_z.o)
# ★ 本批（资源外置）：logo_rgba.bin / icon_mycomputer.bin / icon_recyclebin.bin / icon_terminal.bin /
#   icon_start.bin（16,384 B）**都不再内嵌**（objcopy 那几行已删）—— 它们由 tools/assets_pack_win.py
#   写进系统卷的 /etc/logo.bin、/etc/icon_*.bin，运行期从卷里读。这里只留**开始按钮的内置兜底 mip**
#   （24x24 = 2,304 B；裸 system.img 无卷时用，符号 _binary_icon_start_mini_bin_start/_end）。
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 icon_start_mini.bin icon_start_mini.o)
(cd "$BUILD" && $OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 kaisi.png kaisi_png.o)
# ★ 本批（内核预算）：OS 内核**只复用三份小字体对象**（西文/等宽/兜底 = "启动必需的最小字形"：
#   kmain 的图形栈在**磁盘可用之前**就要用它们画引导日志），中文面（font_simhei_z = 733,584 B）
#   **不再内嵌进系统内核** —— 它搬进"原始区"blob（tools/demo_pack_win.py 的 RAW_EXTRA，
#   见那里的说明：夹具盘都有原始区、卷里的字体只在全量演示盘里），运行期由
#   kernel/font.cpp 的 font_external_load64() 读回 + 解压到 .bss（见 font.cpp 顶部的时机说明）。
#   ★ 安装程序内核**仍然内嵌四份**（它走的是 setup 向导，磁盘/卷在向导里才成型；见下面安装程序
#   内核链接行的 "$BUILD"/font_*_z.o 通配 —— 那一行故意不动）。
cp "$BUILD"/font_bahnschrift_z.o "$BUILD"/font_mono_z.o "$BUILD"/font_fallback_z.o \
   "$BUILD"/icon_start_mini.o "$BUILD/os/"
cp "$BUILD"/kaisi_png.o "$BUILD/os/"      # 只给系统内核（桌面用）
# ★ 本批（预算收口，替代 A4-2a 的"内嵌"做法）：**图标包不再内嵌内核**。
#   原来的做法：build/iconpack.bin 用 objcopy 编成 iconpack_bin.o 链进系统内核（49,192 B），
#   启动期由 icons64 幂等装进系统卷。那 49 KB 就是本批内核越线（余量 648,928 B < R=655,360 B）的
#   直接原因；而同一份字节**本来就要**写进系统卷和内核区尾部原始区 —— 于是改成：
#     ① 交给 tools/demo_pack_win.py 当成第 19 个 blob：进原始区（内核按 LBA 现读，裸盘/空夹具兜底）
#        + 进系统卷 /etc/iconpack.bin（正常交付路径，运行期 src=vfs）；
#     ② kernel/icons64.cpp 的两条来源都改成 demo64_blob_find64()（原始区按需读进 .bss 再查表），
#        内嵌 symbol 与 extern 全部删除 —— 内核二进制里一个图标字节都没有（下面的探针门禁自动覆盖，
#        因为 BLOBS 里每一项都会被 gate.check() 断言"不得出现在内核里"）。
#   内核净减 49,192 B（系统内核；build/iconpack.bin 仍要复制到 build64/ 供打包工具读取）。
cp "$RES/iconpack.bin" "$BUILD/iconpack.bin"
echo "    图标包外置：$RES/iconpack.bin = $(stat -c%s "$RES/iconpack.bin") B -> 原始区 blob + 系统卷 /etc/iconpack.bin（内核里 0 字节）"

echo "==> Rust 模块（gui_rs crate：设计 Token 表 + 主题配色计算；项目路线 C + C++ + Rust）"
# 为什么单独一段：Rust 用 `rustc --target x86_64-unknown-none` 编成**可直接被 ld.lld 链接**
#   的目标文件（gui_rs/gui_rs.o）。
#   ★ 工具链前置（本机已装）：rustup + stable-x86_64-pc-windows-gnu (rustc 1.98.1)，
#     且 `rustup target add x86_64-unknown-none`（装 no_std 的 core/rust-src）。
#   ★ 只进**系统内核**（安装介质不链 Rust 模块）；具体参数与"为什么用 rustup shim 的
#     绝对路径（MSYS2 自带 rustc 会 E0463: can't find crate for `core`）"见 gui_rs/build_rs.sh。
#   ★ 找不到 rustc / 没有那个目标 / 编译失败：build_rs.sh 会**明确报错并非 0 退出**，
#     set -e 让整个构建立刻失败（绝不静默跳过 —— 那样 Rust 模块会悄悄从内核里消失）。
bash gui_rs/build_rs.sh

echo "==> 用户态演示程序（真实 ring3 代码：nasm 平铺二进制 -> objcopy 嵌入内核）"
# user/demo64.asm 是**用户态**程序（ring3，用 int 0x80 与内核通信），不是内核代码：
#   ★ 本批：nasm 只出平铺二进制 build64/user_demo64.bin —— **不再 objcopy 进内核**；
#   交付 = 系统卷 /bin/demo64.bin（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检），
#   空夹具盘由"原始区"兜底（见 kernel/demo64.h）。内核里一个字节都没有它的本体。
$NASM -f bin user/demo64.asm -o "$BUILD/user_demo64.bin"
echo "==> A1 用户态绘图演示（ring3 自己画屏：nasm -f bin -> 交付 = 系统卷 /bin/fbdemo64.bin）"
# user/fbdemo.asm 是 ring3 程序，走 int 0x80 自有 ABI 的 fb_map(9) / fb_flip(10) / fb_present(11)：
#   平铺二进制**不内嵌内核**：交付 = 系统卷 /bin/fbdemo64.bin（调用点见 kernel/kernel64.cpp
#   的 k64_run_raw_demo64；同时 /bin/fbdemo_c.bin 是默认的 C 版）。
$NASM -f bin user/fbdemo.asm -o "$BUILD/user_fbdemo64.bin"

echo "==> ★ A2：用户态 **C** 程序交叉编译（我们自己的最小 libc + 自有 ABI 包装；clang + lld）"
# 见 user/build_user.sh（编译/链接的全部细节与每条选项的理由都在那里）与
# docs/应用层与系统调用说明.md 的"用户态 C 运行时（A2）"节。这里做两件事：
#   1) 把 user/apps/*.c 编成 build64/user_<name>.elf（静态 ELF64）+ build64/user_<name>.bin（平铺 blob）；
#   2) ★ 本批：**不再 objcopy 进内核** —— 交付 = 系统卷 /bin/<name>_c.bin（demo_pack_win.py 写入），
#      空夹具盘由"原始区"兜底（见 kernel/demo64.h）。内核里一个字节都没有这些程序的本体。
# ★ 体积纪律：单条上限 8 页 = 32768B（见 user/build_user.sh 的 MAX_BLOB）。
# ★ 默认集：hello（hello world）、libctest（printf 子集 + malloc 压力）、fbdemo（C 版 A1 演示）；
#   VIMTU_USER_FBDEMO=asm 时 fbdemo 换回 A1 汇编版（user/fbdemo.asm）。
if [ "${VIMTU_USER_FBDEMO:-c}" = "asm" ]; then
    VIMTU_USER_APPS="${VIMTU_USER_APPS:-hello libctest}"
else
    VIMTU_USER_APPS="${VIMTU_USER_APPS:-hello libctest fbdemo drmdemo}"
fi
# ★ v0.9.12：drmdemo（DRM/KMS + evdev 的 ring3 验收程序）进默认集 —— 产物是
#   build64/user_drmdemo.elf（真进程跑，由 kernel/drm64.cpp 的 drm64_demo64 装载）；
#   交付 = 系统卷 /bin/drmdemo.elf（tools/demo_pack_win.py 的 VOL_ONLY，逐字节回读自检）。
for app in $VIMTU_USER_APPS; do
    bash user/build_user.sh "$app" "$BUILD"
    echo "    演示程序（卷交付）：user/apps/$app.c -> $BUILD/user_${app}.bin（$(stat -c%s "$BUILD/user_${app}.bin") B）"
done

echo "==> ★ A4-1：ring3 shell（**交付 = 系统卷里的 /bin/shell.bin**，不内嵌内核）"
# 交付方式（本批次的核心要求：内核只负责"把它装进用户态并跑起来"）：
#   1) user/shell/build_shell.sh 用 user/lib（自研最小 libc + 自有 ABI 包装）编出静态 ELF64
#      -> $BUILD/shell.elf / shell.bin；
#   2) tools/make_shellvol.py 把 shell.bin 写进一块 VimtuFS2 **v4** 卷（/bin/shell.bin +
#      /etc/sh64hello.txt + /tmp(0777)）-> $BUILD/shellvol.img（写完会逐字节回读自检）；
#   3) 系统镜像装完之后，同一条命令再把它放进演示/验收盘的主分区（LBA 32584）
#      -> $BUILD/sysdisk.img；内核二进制里**不含** shell 的字节（后面有一条断言）。
# ★ v0.5.8：先生成"预设头像 + 内置示例壁纸"（build64/presets/），再由 make_shellvol 打进卷内的
#   /Wallpapers（壁纸）与 /Avatars（头像）——**两个目录分开**，这是用户点名的根目录规范。
#   用户自己的壁纸放 res/wallpapers/，会被同一条命令一起写进 /Wallpapers/。
$PY tools/make_presets.py --out "$BUILD/presets"
bash user/shell/build_shell.sh "$BUILD"
$PY tools/make_shellvol.py --shell "$BUILD/shell.bin" --vol "$BUILD/shellvol.img"

# ★ v0.12.4：**用户栈一致性门禁**（放在任何 ring3 驱动被编译之前）
# 为什么要有它：bbdrv/tccdrv/luadrv/makedrv/mpdrv 都要把内核摆好的初始栈搬到自己的大栈，
#   各自写死了"内核栈顶 = U64_STACK_VA64 + 0x…"。v0.12.4 把内核用户栈 16 KiB -> 64 KiB 时，
#   这五处没跟着改 -> busybox/tcc/lua/make/micropython 一进 ring3 就 #PF（真事故，实测见
#   tools/drv_stack_gate.py 头部）。这里把它变成**构建期失败**，而不是等验收红。
"$PY" tools/drv_stack_gate.py

echo "==> ★ A3：musl 静态程序（third_party/musl 的 libc.a；编译/链接全在 tools/musl_build_win.sh 里）"
# 见 tools/musl_build_win.sh 与 docs/应用层与系统调用说明.md 的"musl（A3 第一步）"节：
#   * 该脚本用 **musl 自己的头文件 + musl 的 lib/libc.a + 自写 _start + tools/musl_hello64.ld**
#     链出 build64/musl_hello.elf（静态 ELF64，钉在用户窗口 4GiB 起、无 PT_INTERP/无重定位）；
#   * ★ 本批：**不再内嵌进内核** —— 交付 = 系统卷 /musl_hello.elf（tools/demo_pack_win.py
#     构建期写入 + 逐字节回读自检），空夹具盘由"原始区"兜底（见 kernel/demo64.h）。
#     启动期由 kernel64.cpp 的 musl64_install64() 保证它在卷里，再从盘上读出来、作为
#     **真进程**进 ring3 —— 见 musl64_demo64。
# ★ 体积记账（本批）：这份 blob 已**不在** kernel64_os.bin 里（构建输出里有精确值）。
bash tools/musl_build_win.sh "$BUILD/musl_hello.elf"
# ★ A3 下半（体积）：写卷前去掉符号表 —— 卷里那份只按程序头表装载，.symtab/.strtab/.shstrtab
#   一个字节都用不到（musl 静态 ELF 的符号表约 9 KB）；musl64_test 只断言 16384 < size < 65536，
#   tools/musl_build_win.sh 里那份自检照旧跑在 strip **之前**（它只解析 ELF 头/程序头）。
$OBJCOPY --strip-all "$BUILD/musl_hello.elf"
echo "    演示程序（卷交付）：$BUILD/musl_hello.elf = $(stat -c%s "$BUILD/musl_hello.elf") B（musl libc.a 静态链接；已 strip 符号表）"
echo "==> ★ A3 下半：动态链接（我们自己的 ld.so + libfoo.so + dynhello.elf；构建期自检见脚本）"
# 见 tools/dynlink_build_win.sh 与 docs/应用层与系统调用说明.md 的"A3 下半：动态链接"节：
#   * 三份产物都**不塞进**用户窗口的 64KiB 装载区，而是启动期由内核幂等装进 VimtuFS2：
#       /lib/ldvimtu.so（解释器） /lib/libfoo.so（共享库） /dynhello.elf（动态主程序）；
#   * ★ 本批：**不再内嵌进内核** —— 交付 = 系统卷里的 /lib/ldvimtu.so、/lib/libfoo.so、
#     /dynhello.elf（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；空夹具盘由
#     "原始区"兜底（见 kernel/demo64.h）。
bash tools/dynlink_build_win.sh "$BUILD"
echo "    演示程序（卷交付）：$(stat -c%s "$BUILD/ldvimtu.so") + $(stat -c%s "$BUILD/libfoo.so") + $(stat -c%s "$BUILD/dynhello.elf") = $(( $(stat -c%s "$BUILD/ldvimtu.so") + $(stat -c%s "$BUILD/libfoo.so") + $(stat -c%s "$BUILD/dynhello.elf") )) B"

echo "==> ★ A4-2b：TinyCC（**交付 = 系统卷里的 /tcc + /bin/tcc + /lib/tcc.bin**，内核里一个字节都不加）"
# 为什么这样交付（内核区只剩 ~187 KB；tcc 是 280 KB 量级的编译器）：
#   1) tools/tcc_build_win.sh 手写构建（不走上游 configure/Makefile，理由见那个脚本的头部）：
#        * build64/tcc.bin  —— 真 tcc：静态 ELF64，**非 PIC、按 4GiB+0x90000 定址**（-mcmodel=large）
#        * build64/tcc      —— 装载驱动（< 64 KiB，走内核的主程序装载器）：它 mmap 到 4GiB+0x90000、
#                              把 tcc 的段搬进去、改 auxv、jmp 进 tcc（详见 user/apps/tcc/tccdrv.c）
#        * build64/tcc_stage/ —— /tcc 那棵树的离线镜像（libtcc1.a + musl 头 + crt1.o/crti.o/crtn.o/libc.a）
#   2) tools/tcc_pack_win.py 把上面这些东西 + A4-1 的 shell 一起离线写进**同一块** VimtuFS2 卷
#      （写完逐字节回读自检；tcc.bin 单文件 282 KB 要用卷格式的**二级间接**，写入器在 A4-1 那份上补了这一层）。
#   3) **内核二进制里搜不到 tcc 的字节**（后面有断言）—— 这正是"内核区只剩 187 KB"的纪律要求。
bash tools/tcc_build_win.sh "$BUILD"

echo "==> ★ A4-4a/A4-4c：Lua 5.4.7（**交付 = 系统卷里的 /bin/lua + /lib/lua.bin + /tcc/demo/*.lua**）"
# 交付方式与 tcc 同构（内核里一个字节都不加；内核区只剩 ~187 KB）：
#   * tools/lua_build_win.sh：
#       build64/lua.bin —— 真解释器：静态 musl、非 PIC、按 4GiB+0x90000 定址（-mcmodel=large）；
#       build64/lua     —— 装载驱动（< 64 KiB，走内核主程序装载器）：mmap 到 4GiB+0x90000、
#                          搬段、改 auxv、jmp 进 Lua（详见 user/lua/luadrv.c）
#   * tools/lua_pack_win.py 把上面两件 + user/lua/demo/*.lua 装进"tcc 那块卷"（逐字节回读自检）。
bash tools/lua_build_win.sh "$BUILD"

echo "==> ★ A4-4c：用户态 gzip/gunzip（**交付 = 系统卷里的 /bin/gzip + /bin/gunzip**）"
# tools/gzip_build_win.sh：自足（不引 user/lib / musl）的 < 64 KiB 静态 ELF64 —— 直接走内核的
# 主程序装载器（`run /bin/gzip ...`），deflate = fixed-Huffman + stored，inflate = 完整实现。
bash tools/gzip_build_win.sh "$BUILD"

# ★★ v0.11.0：MicroPython（交付 = 系统卷 /bin/mp + /lib/micropython.bin，内核映像里一个字节都不加）
#   1) tools/micropython_build_win.sh 手写构建（不走 upstream Makefile：qstr/genhdr 自己串，
#      **不用 mpy-cross**；静态非 PIC、按 4GiB+0x90000 定址、链我们自己的 musl libc.a）：
#        build64/micropython.bin —— 真解释器（静态 ELF64，267,904 B），由驱动 mmap 后 jmp 进去；
#        build64/mp              —— 装载驱动（< 64 KiB，17,112 B），走内核主程序装载器
#                                   （与 /bin/lua 同构：内核只装"主程序"，PT_LOAD 必须在用户窗口低 64 KiB）。
#   2) 构建期硬断言：两个 ELF 的段/入口/装载窗口逐条检查（tools/micropython_check_elf.py），
#      不过就 set -e 直接中断 —— 绝不让一个装不进窗口的映像进卷。
#   3) 交付只落 build64/，由 tools/micropython_pack_win.py 写进系统卷（逐字节回读自检）。
echo "==> ★ v0.11.0：MicroPython（/bin/mp 驱动 + /lib/micropython.bin 解释器）"
bash tools/micropython_build_win.sh "$BUILD"
# ★ v0.9.43（W0）：**用户态 PE 只读体检器 /bin/peinfo**（交付 = 系统卷里的文件，不进内核镜像）。
#   它是 W1/W2/W3 的前置：在写任何一个 Win32 API 之前，先用它把真实 exe 的**导入表**读出来，
#   否则就是照猜写一遍、再发现清单不对。产物只落 build64/peinfo（静态 ELF64，< 64 KiB）。
bash tools/peinfo_build_win.sh "$BUILD"
# ★ v0.9.44（W1）：**用户态 PE 装载器 /bin/peload**（交付 = 系统卷里的文件，不进内核镜像）。
#   做的是：解析 PE32+ -> mmap 映像 -> 逐节拷贝 -> DIR64 重定位 -> 填 IAT（Win64 桩跳板）
#   -> 按节 mprotect（先 RW 写、再 R|X 收紧）-> **直接 call AddressOfEntryPoint** 并拿回返回值。
#   ★ 内核 0 行改动：ring3 已有 mmap(9)/mprotect(10)，PE 装载纯粹是用户态的事。
bash tools/peload_build_win.sh "$BUILD"
#   ★ W0 语料：三份**真 PE**（mingw-w64 现场编，不手搓）—— 极小无导入 / 控制台+CRT / GUI+MessageBoxA。
#     没装 mingw 的机器上**不该让整个构建失败**：只 WARN 跳过（tests/peinfo64_test.py 会把
#     语料相关的断言记 SKIP，而不是假装通过）。
"$PY" tools/pex_corpus_build.py || echo "    WARN: pexcorpus 未建成（缺 mingw-w64？）—— /bin/peinfo 仍会装进卷"
#   ★ v0.7.5：用户态 dpkg/apt（.deb 安装）——静态 ELF64，< 64 KiB 主程序窗口
# ★ v0.9.42（L1）：不再编译 user/dpkg/dpkg.c —— dpkg/apt 现在由 /bin/vpkg 的**同一个二进制**
#   按 argv[0] 的 basename 提供前端（见 user/store/vpkg.c 文件头）。旧的那套独立 .deb 引擎
#   （只认 gzip、靠外部 tar 解包、不处理依赖、卸载只删记录）已废弃，不再进卷。
#   下面的 tools/dpkg_pack_win.py 装的是 build64/store/vpkg.elf。
#   ★ v0.9.30：用户态 vmtool（ACL / 配额 / 日志 / 快照 的 ring-3 入口）——静态 ELF64，< 64 KiB 主程序窗口
bash tools/vmtool_build_win.sh "$BUILD"
#   ★ v0.9.33：ring3 驱动框架的两个用户态程序（ext4svc 驱动服务 + drvwatch 看门狗观察者）
#   同一套静态 ELF64 / < 64 KiB 主程序窗口约束；它们靠内核 proc64_start_elf64_argv64 拉起，
#   argv 里带 "驱动器号" 与 "卷起始 LBA"，所以服务不需要猜自己该服务哪块盘。
bash tools/drivers_build_win.sh "$BUILD"

echo "==> ★ A3 下半：FPU/xmm 上下文回归程序（user/xmmsse.asm；两个进程同时跑）"
# 见 user/xmmsse.asm 顶部说明：同一份 ELF 起两个真进程、各自核对 16 个 xmm 是否被对方污染。
# 链接脚本 user/xmmsse_elf64.ld（不是 hello_elf64.ld）：本程序只有 FPU 回归、没有段权限断言，
# 所以贴紧排布 + --strip-all —— 9456 B -> 约 2.3 KB。★ 本批：这份字节**不内嵌内核**，
# 交付 = 系统卷 /xmmsse.elf（tools/demo_pack_win.py 写入 + 逐字节回读自检；空夹具盘走"原始区"）。
# 安全性依据（装载器不做页同余检查、同页复用物理页）写在那个脚本的头部注释里。
$NASM -f elf64 user/xmmsse.asm -o "$BUILD/xmmsse.o"
$LD -m elf_x86_64 --strip-all -T user/xmmsse_elf64.ld -o "$BUILD/xmmsse.elf" "$BUILD/xmmsse.o"
echo "    演示程序（卷交付）：$BUILD/xmmsse.elf = $(stat -c%s "$BUILD/xmmsse.elf") B"
echo "==> 可安装应用示例（VAP64：nasm -> tools/make_vap.py；交付 = 系统卷 /hello.vap）"
# user/hello64.asm 是 ring3 程序；tools/make_vap.py 给它加 32B VAP64 头（含代码段 CRC32）；
# ★ 本批：整个 .vap **不内嵌内核**（app64.cpp 启动时保证它在 VimtuFS2 的 /hello.vap 里，
# 再从盘上读出来跑；空夹具盘回落到构建期"原始区"）。

echo "==> 多进程演示程序（批次 C：fork/execve/wait4/kill；交付 = 系统卷文件）"
# user/proc64.asm 是 ring3 程序，用 syscall 指令；链接脚本复用 user/hello_elf64.ld
# （把映像钉在用户窗口 4GiB 起、低于 USER64_STACK_VA64 —— elf64.cpp 会拒绝越界的 PT_LOAD）。
# proc64.cpp 保证它装成 VimtuFS2 的 /proc64.elf，再由 proc64_demo64() 以 init 进程跑起来。
$NASM -f elf64 user/proc64.asm -o "$BUILD/proc64.o"
$LD -m elf_x86_64 --strip-all -T user/hello_elf64.ld -o "$BUILD/proc64.elf" "$BUILD/proc64.o"
echo "==> pipe64：ring3 管道演示（批次 D：fork 后父子各持一端；交付 = 系统卷文件）"
# user/pipe64.asm 用 syscall 指令走 Linux ABI：pipe(22)/fork(57)/read(0)/write(1)/close(3)/
# nanosleep(35)/wait4(61)/exit(60)。proc64.cpp 保证它装成 /pipe64.elf，再由
# proc64_pipe_demo64() 当成一个真进程跑起来（fork 后子写父读）。
$NASM -f elf64 user/pipe64.asm -o "$BUILD/pipe64.o"
$LD -m elf_x86_64 --strip-all -T user/hello_elf64.ld -o "$BUILD/pipe64.elf" "$BUILD/pipe64.o"

echo "==> ★ A5 前置：/evshm.elf（用户态输入事件投递 + 共享内存缓冲演示；只嵌**系统内核**）"
# user/apps/evshm_demo.c 用自研 user/lib 编成**静态 ELF64**（链接脚本 user/apps/evshm_demo.ld：
# 4GiB 基址 + .text.start + .l* 段；无 PT_INTERP/PT_DYNAMIC/重定位），
# kernel/proc64.cpp 启动期幂等把它装进 VimtuFS2 的 /evshm.elf，再以**真进程**跑起来
# （演示要 fork：父子两个进程共享同一块 shm；blob 路径没有进程上下文，fork 会是 -ENOSYS）。
# 体积记账：这份 blob 只进**系统内核**（安装介质不链 proc64.cpp，也没有 ELF64 加载器）。
EVSHM_DIR="$BUILD/uapps/evshm"
mkdir -p "$EVSHM_DIR"
EVSHM_UCFLAGS="--target=x86_64-unknown-none-elf -nostdinc -I user/lib \
 -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
 -mcmodel=large -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-avx \
 -fno-asynchronous-unwind-tables -fno-unwind-tables \
 -ffunction-sections -fdata-sections -std=c11 -O2 -Wall -Wextra"
EVSHM_ASFLAGS="--target=x86_64-unknown-none-elf -nostdinc -ffreestanding -fno-pic -fno-pie \
 -ffunction-sections -fdata-sections -Wall -Wextra"
EVSHM_OBJS=""
for src in syscall.c string.c stdlib.c stdio.c fb.c; do
    clang $EVSHM_UCFLAGS -c "user/lib/$src" -o "$EVSHM_DIR/lib_${src%.c}.o"
    EVSHM_OBJS="$EVSHM_OBJS $EVSHM_DIR/lib_${src%.c}.o"
done
for src in crt0.S syscall.S; do
    clang $EVSHM_ASFLAGS -c "user/lib/$src" -o "$EVSHM_DIR/lib_${src%.S}_asm.o"
    EVSHM_OBJS="$EVSHM_OBJS $EVSHM_DIR/lib_${src%.S}_asm.o"
done
clang $EVSHM_UCFLAGS -c user/apps/evshm_demo.c -o "$EVSHM_DIR/evshm_demo.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/evshm.elf" $EVSHM_OBJS "$EVSHM_DIR/evshm_demo.o"
# 自检（纯 Python 解析 ELF 头/程序头）：PT_LOAD 落在 4GiB..4GiB+64KiB、无 PT_INTERP/PT_DYNAMIC、
# 程序头表在首个 PT_LOAD 内、入口在某个段里 —— 这些是 kernel/elf64.cpp 的硬门槛，提前拦住。
$PY - "$BUILD/evshm.elf" <<'PYEVSHM'
import struct, sys
path = sys.argv[1]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "必须是 ET_EXEC / x86_64"
entry = struct.unpack_from("<Q", d, 24)[0]
phoff = struct.unpack_from("<Q", d, 32)[0]
phentsize, phnum = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
assert phentsize == 56 and 0 < phnum <= 16, "程序头表不合法"
LO, HI = 0x100000000, 0x100000000 + 0x10000
segs, nload, first_off, first_filesz = [], 0, None, None
for i in range(phnum):
    p = phoff + i * phentsize
    ptype = struct.unpack_from("<I", d, p)[0]
    poff, pva, _ppa, pfsz, pmsz, _al = struct.unpack_from("<QQQQQQ", d, p + 8)
    if ptype == 3:
        raise SystemExit("ERROR: 出现 PT_INTERP（内核只做静态装载）")
    if ptype == 2:
        raise SystemExit("ERROR: 出现 PT_DYNAMIC（静态链接不该有）")
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = poff, pfsz
    assert pmsz >= pfsz and poff + pfsz <= len(d), "段文件范围越界"
    assert pva >= LO and pva + pmsz <= HI, "PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (pva, pmsz)
    assert (pva + pmsz + 0xFFF) & ~0xFFF <= HI, "PT_LOAD 页对齐后压到用户栈区"
    segs.append((pva, pmsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "入口不在任何 PT_LOAD 内"
assert first_off == 0 and phoff + phnum * phentsize <= first_filesz, "程序头表不在首个 PT_LOAD 内"
assert len(d) <= 96 * 1024, "文件超过内核读盘缓冲 96 KiB"
print("    evshm.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (entry, phnum, nload, len(d)))
PYEVSHM
echo "    演示程序（卷交付）：$BUILD/evshm.elf = $(stat -c%s "$BUILD/evshm.elf") B（静态 ELF64；proc64.cpp 保证它在系统卷 /evshm.elf 里）"

echo "==> ★ A5：/wlclient.elf（Wayland 基础骨架的 ring3 客户端；只嵌**系统内核**）"
# user/apps/wlclient.c 用自研 user/lib 编成**静态 ELF64**（链接脚本复用 user/apps/evshm_demo.ld：
# 4GiB 基址 + .text.start + .l* 段；无 PT_INTERP/PT_DYNAMIC/重定位），
# kernel/wl64.cpp 启动期幂等把它装进 VimtuFS2 的 /wlclient.elf，再以**真进程**跑起来。
# 源文件清单**不复制** EVSHM 那一份（只加 Wayland 包装 user/lib/wl.c）：多编出来的目标文件
# 不会进别人的链接行，也就不会挪动 evshm/sig64 的字节。
# 入口用 user/lib/crt0.S（argc=1、argv[0]="user64"）：本程序**不靠 argv**，full/short 模式由
# /etc/wl64_probe 探针决定（内核与客户端各自判一次同一个文件，见 kernel/wl64.h 与 wlclient.c）。
WL_DIR="$BUILD/uapps/wlclient"
mkdir -p "$WL_DIR"
WL_OBJS=""
for src in syscall.c string.c stdlib.c stdio.c wl.c; do
    clang $EVSHM_UCFLAGS -c "user/lib/$src" -o "$WL_DIR/lib_${src%.c}.o"
    WL_OBJS="$WL_OBJS $WL_DIR/lib_${src%.c}.o"
done
for src in crt0.S syscall.S; do
    clang $EVSHM_ASFLAGS -c "user/lib/$src" -o "$WL_DIR/lib_${src%.S}_asm.o"
    WL_OBJS="$WL_OBJS $WL_DIR/lib_${src%.S}_asm.o"
done
clang $EVSHM_UCFLAGS -c user/apps/wlclient.c -o "$WL_DIR/wlclient.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/wlclient.elf" $WL_OBJS "$WL_DIR/wlclient.o"
# 自检（纯 Python 解析 ELF 头/程序头，判据与 evshm.elf 完全相同：PT_LOAD 落在装载区、无
# PT_INTERP/PT_DYNAMIC、程序头表在首个 PT_LOAD 内、入口在某个段里）—— kernel/elf64.cpp 的硬门槛。
$PY - "$BUILD/wlclient.elf" <<'PYWL'
import struct, sys
path = sys.argv[1]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "必须是 ET_EXEC / x86_64"
entry = struct.unpack_from("<Q", d, 24)[0]
phoff = struct.unpack_from("<Q", d, 32)[0]
phentsize, phnum = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
assert phentsize == 56 and 0 < phnum <= 16, "程序头表不合法"
LO, HI = 0x100000000, 0x100000000 + 0x10000
segs, nload, first_off, first_filesz = [], 0, None, None
for i in range(phnum):
    p = phoff + i * phentsize
    ptype = struct.unpack_from("<I", d, p)[0]
    poff, pva, _ppa, pfsz, pmsz, _al = struct.unpack_from("<QQQQQQ", d, p + 8)
    if ptype == 3:
        raise SystemExit("ERROR: 出现 PT_INTERP（内核只做静态装载）")
    if ptype == 2:
        raise SystemExit("ERROR: 出现 PT_DYNAMIC（静态链接不该有）")
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = poff, pfsz
    assert pmsz >= pfsz and poff + pfsz <= len(d), "段文件范围越界"
    assert pva >= LO and pva + pmsz <= HI, "PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (pva, pmsz)
    assert (pva + pmsz + 0xFFF) & ~0xFFF <= HI, "PT_LOAD 页对齐后压到用户栈区"
    segs.append((pva, pmsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "入口不在任何 PT_LOAD 内"
assert first_off == 0 and phoff + phnum * phentsize <= first_filesz, "程序头表不在首个 PT_LOAD 内"
assert len(d) <= 96 * 1024, "文件超过内核读盘缓冲 96 KiB"
print("    wlclient.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (entry, phnum, nload, len(d)))
PYWL
# ★ 体积纪律（与 shell/tcc/lua/gzip/edit 同一条）：/wlclient.elf **不内嵌进内核** —— 它是
#   "系统卷里的文件"，由验收夹具写进卷（tests/wl64_test.py 的夹具盘）；内核只在卷里按路径找它，
#   找不到就如实打一行 [WL64] demo skipped (no elf on vfs)。理由：system.img 的内核余量只剩
#   ~700 KB 的硬线（tests/a42a64_test.py 断言），而这个 blob 值 ~18 KB；更重要的是这本来就是
#   本项目对"可交付程序"的一贯交付方式（内核里搜不到它的字节 —— 见下面那条断言）。
echo "    /wlclient.elf = $(stat -c%s "$BUILD/wlclient.elf") B（**不内嵌**：由夹具写进系统卷 /wlclient.elf）"
# ★ B-wm：Ring 3 合成器 + 两个真客户端（user/wm/*.c）—— **不内嵌**，卷交付（同 /wlclient.elf）。
#   为什么放这里：三者共用同一批 user/lib 目标文件（WL_OBJS），也不进任何人的链接行。
#   交付路径（由验收夹具 / tools/wm_pack_win.py 写进系统卷）：/bin/wm.elf、/wmclock.elf、/wmpanel.elf。
#   ★ 内核**不会**把它们内嵌：kernel/wl64.cpp 只按路径在卷里找 /bin/wm.elf；找不到就打
#     [WL64] wm skipped (no elf on vfs)。下面还有一条"内核二进制里搜不到 wm.elf 字节"的断言。
WM_DIR="$BUILD/uapps/wm"
mkdir -p "$WM_DIR"
WM_OBJS=""
for src in syscall.c string.c stdlib.c stdio.c fb.c wl.c; do
    clang $EVSHM_UCFLAGS -c "user/lib/$src" -o "$WM_DIR/lib_${src%.c}.o"
    WM_OBJS="$WM_OBJS $WM_DIR/lib_${src%.c}.o"
done
for src in crt0.S syscall.S; do
    clang $EVSHM_ASFLAGS -c "user/lib/$src" -o "$WM_DIR/lib_${src%.S}_asm.o"
    WM_OBJS="$WM_OBJS $WM_DIR/lib_${src%.S}_asm.o"
done
clang $EVSHM_UCFLAGS -I user/wm -c user/wm/wmabi.c -o "$WM_DIR/wmabi.o"
WM_OBJS="$WM_OBJS $WM_DIR/wmabi.o"
for app in wm wmclock wmpanel; do
    clang $EVSHM_UCFLAGS -I user/wm -c "user/wm/$app.c" -o "$WM_DIR/$app.o"
    $LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
        -o "$BUILD/$app.elf" $WM_OBJS "$WM_DIR/$app.o"
    # 自检（判据与 evshm/wlclient 完全相同：静态 ET_EXEC、PT_LOAD 落在 4GiB..4GiB+64KiB、
    # 无 PT_INTERP/PT_DYNAMIC、程序头表在首个 PT_LOAD 内、入口在某个段里、文件 <= 96 KiB）
    "$PY" - "$BUILD/$app.elf" "$app" <<'PYWM'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "必须是 ET_EXEC / x86_64"
entry = struct.unpack_from("<Q", d, 24)[0]
phoff = struct.unpack_from("<Q", d, 32)[0]
phentsize, phnum = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
assert phentsize == 56 and 0 < phnum <= 16, "程序头表不合法"
LO, HI = 0x100000000, 0x100000000 + 0x10000
segs, nload, first_off, first_filesz = [], 0, None, None
for i in range(phnum):
    p = phoff + i * phentsize
    ptype = struct.unpack_from("<I", d, p)[0]
    poff, pva, _ppa, pfsz, pmsz, _al = struct.unpack_from("<QQQQQQ", d, p + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = poff, pfsz
    assert pmsz >= pfsz and poff + pfsz <= len(d), "%s 段文件范围越界" % name
    assert pva >= LO and pva + pmsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, pva, pmsz)
    assert (pva + pmsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((pva, pmsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and phoff + phnum * phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 96 * 1024, "%s 文件超过内核读盘缓冲 96 KiB" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, phnum, nload, len(d)))
PYWM
    echo "    /bin/$app.elf <- build64/$app.elf = $(stat -c%s "$BUILD/$app.elf") B（**不内嵌**，卷交付）"
done

echo "==> ★ Ring 3 文字栈：/bin/fontdemo（用户态画字；**不内嵌**内核，卷交付）"
# 交付纪律与 /bin/wm.elf、/wlclient.elf 完全相同：**内核二进制里一个字节都不加** ——
#   源码 = user/apps/fontdemo.c + user/lib/font64.c（stb_truetype v1.26 单头文件，public domain/MIT）；
#   产物只落 build64/fontdemo.elf，由 tools/fontdemo_pack_win.py 装进系统卷的 /bin/fontdemo.elf，
#   字库（四份 TTF 子集）+ 合成器（/lib/wm.elf）也由那一步写进卷。
# ★ font64.c 必须开 SSE：stb_truetype 是浮点代码，而 x86_64 的 float 返回值走 xmm 寄存器
#   （-mno-sse 下编译器直接报 "SSE register return with SSE disabled"）。内核给 ring3 开了
#   CR4.OSFXSR|OSXMMEXCPT、清了 CR0.EM/TS，并按任务 fxsave64/fxrstor64（kernel/task64.cpp:188-234），
#   user/xmmsse.asm（fpu64_demo64）就是这条能力的回归证据。所以**只对这两份新文件**加 -msse -msse2，
#   其余用户态运行时保持 -mno-sse 不变（既有字节级行为一个字不动）。
FONTDEMO_DIR="$BUILD/uapps/fontdemo"
mkdir -p "$FONTDEMO_DIR"
FONTDEMO_OBJS=""
for src in syscall.c string.c stdlib.c stdio.c wl.c; do
    clang $EVSHM_UCFLAGS -c "user/lib/$src" -o "$FONTDEMO_DIR/lib_${src%.c}.o"
    FONTDEMO_OBJS="$FONTDEMO_OBJS $FONTDEMO_DIR/lib_${src%.c}.o"
done
for src in crt0.S syscall.S; do
    clang $EVSHM_ASFLAGS -c "user/lib/$src" -o "$FONTDEMO_DIR/lib_${src%.S}_asm.o"
    FONTDEMO_OBJS="$FONTDEMO_OBJS $FONTDEMO_DIR/lib_${src%.S}_asm.o"
done
clang $EVSHM_UCFLAGS -msse -msse2 -c user/lib/font64.c -o "$FONTDEMO_DIR/font64.o"
clang $EVSHM_UCFLAGS -msse -msse2 -DVIMTUOS_VERSION_STR=\"$VIMTUOS_VERSION\" \
      -c user/apps/fontdemo.c -o "$FONTDEMO_DIR/fontdemo.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/fontdemo.elf" $FONTDEMO_OBJS "$FONTDEMO_DIR/font64.o" "$FONTDEMO_DIR/fontdemo.o"
# 自检（判据与 evshm/wlclient/wm 完全相同：静态 ET_EXEC、PT_LOAD 落在 4GiB..4GiB+64KiB、
# 无 PT_INTERP/PT_DYNAMIC、程序头表在首个 PT_LOAD 内、入口在某个段里、文件 <= 96 KiB）
"$PY" - "$BUILD/fontdemo.elf" fontdemo <<'PYFONTDEMO'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "必须是 ET_EXEC / x86_64"
entry = struct.unpack_from("<Q", d, 24)[0]
phoff = struct.unpack_from("<Q", d, 32)[0]
phentsize, phnum = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
assert phentsize == 56 and 0 < phnum <= 16, "程序头表不合法"
LO, HI = 0x100000000, 0x100000000 + 0x10000
segs, nload, first_off, first_filesz = [], 0, None, None
for i in range(phnum):
    p = phoff + i * phentsize
    ptype = struct.unpack_from("<I", d, p)[0]
    poff, pva, _ppa, pfsz, pmsz, _al = struct.unpack_from("<QQQQQQ", d, p + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = poff, pfsz
    assert pmsz >= pfsz and poff + pfsz <= len(d), "%s 段文件范围越界" % name
    assert pva >= LO and pva + pmsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, pva, pmsz)
    assert (pva + pmsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((pva, pmsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and phoff + phnum * phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 96 * 1024, "%s 文件超过内核读盘缓冲 96 KiB" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, phnum, nload, len(d)))
PYFONTDEMO
echo "    /bin/fontdemo.elf = $(stat -c%s "$BUILD/fontdemo.elf") B（**不内嵌**：由 tools/fontdemo_pack_win.py 装进系统卷）"

# ★ v0.14.2 第十七批（②GUI + 内核内应用搬用户态）：/bin/calc.elf
#   为什么先搬「计算器」：它是内核里最小、最自足的应用（kernel/calc64.cpp 639 行）——不碰 VFS、
#   不起线程、不读配置、没有图片。搬走的是**决定长什么样**的活（窗口尺寸/按钮网格/命中/状态机/
#   数字字形全在 user/apps/calc.c 里），内核只留 wl surface + shm + seat 事件这套"传话递东西"的通道。
#   交付纪律与 /bin/fontdemo.elf 完全相同：**内核二进制里一个字节都不加**，只落 build64/calc.elf，
#   由 tools/fontdemo_pack_win.py 装进系统卷的 /bin/calc.elf（<= 64 KiB，老装载区上限）。
echo "==> ★ 第十七批：/bin/calc.elf（内核计算器搬用户态；**不内嵌**内核）"
CALC_DIR="$BUILD/uapps/calc"
mkdir -p "$CALC_DIR"
clang $EVSHM_UCFLAGS -c user/apps/calc.c -o "$CALC_DIR/calc.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/calc.elf" $FONTDEMO_OBJS "$CALC_DIR/calc.o"
"$PY" - "$BUILD/calc.elf" calc <<'PYCALC'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
phoff, phentsize, phnum = e_phoff, e_phentsize, e_phnum
nload = 0
first_off = None
segs = []
for i in range(phnum):
    poff = phoff + i * phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    pflags, = struct.unpack_from("<I", d, poff + 4)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and phoff + phnum * phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, phnum, nload, len(d)))
PYCALC
echo "    /bin/calc.elf = $(stat -c%s "$BUILD/calc.elf") B（**不内嵌**：随 fontvol 装进系统卷）"

echo "==> ★ 第十九批：/bin/mines.elf（内核扫雷搬用户态；**不内嵌**内核）"
MINES_DIR="$BUILD/uapps/mines"
mkdir -p "$MINES_DIR"
clang $EVSHM_UCFLAGS -c user/apps/mines.c -o "$MINES_DIR/mines.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/mines.elf" $FONTDEMO_OBJS "$MINES_DIR/mines.o"
"$PY" - "$BUILD/mines.elf" mines <<'PYMINES'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYMINES
echo "    /bin/mines.elf = $(stat -c%s "$BUILD/mines.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
echo "==> ★ 第二十一批：/bin/notepad.elf（内核记事本搬用户态；**不内嵌**内核）"
NOTEPAD_DIR="$BUILD/uapps/notepad"
mkdir -p "$NOTEPAD_DIR"
clang $EVSHM_UCFLAGS -c user/apps/notepad.c -o "$NOTEPAD_DIR/notepad.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/notepad.elf" $FONTDEMO_OBJS "$NOTEPAD_DIR/notepad.o"
"$PY" - "$BUILD/notepad.elf" notepad <<'PYNPAD'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYNPAD
echo "    /bin/notepad.elf = $(stat -c%s "$BUILD/notepad.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
echo "==> ★ 第二十二批：/bin/taskmgr.elf（内核系统监视器搬用户态；**不内嵌**内核）"
TASKMGR_DIR="$BUILD/uapps/taskmgr"
mkdir -p "$TASKMGR_DIR"
clang $EVSHM_UCFLAGS -c user/apps/taskmgr.c -o "$TASKMGR_DIR/taskmgr.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/taskmgr.elf" $FONTDEMO_OBJS "$TASKMGR_DIR/taskmgr.o"
"$PY" - "$BUILD/taskmgr.elf" taskmgr <<'PYTMGR'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYTMGR
echo "    /bin/taskmgr.elf = $(stat -c%s "$BUILD/taskmgr.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
echo "==> ★ 第二十三批：/bin/monitor.elf（内核内置窗口搬用户态；**不内嵌**内核）"
MONITOR_DIR="$BUILD/uapps/monitor"
mkdir -p "$MONITOR_DIR"
clang $EVSHM_UCFLAGS -c user/apps/monitor.c -o "$MONITOR_DIR/monitor.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/monitor.elf" $FONTDEMO_OBJS "$MONITOR_DIR/monitor.o"
"$PY" - "$BUILD/monitor.elf" monitor <<'PYMONITOR'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYMONITOR
echo "    /bin/monitor.elf = $(stat -c%s "$BUILD/monitor.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
echo "==> ★ 第二十三批：/bin/about.elf（内核内置窗口搬用户态；**不内嵌**内核）"
ABOUT_DIR="$BUILD/uapps/about"
mkdir -p "$ABOUT_DIR"
clang $EVSHM_UCFLAGS -c user/apps/about.c -o "$ABOUT_DIR/about.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/about.elf" $FONTDEMO_OBJS "$ABOUT_DIR/about.o"
"$PY" - "$BUILD/about.elf" about <<'PYABOUT'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYABOUT
echo "    /bin/about.elf = $(stat -c%s "$BUILD/about.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
# ★ 第三十一批：内核回收站窗口搬用户态 —— /bin/recycle.elf（window 460x300；ABI 54/55/50/51/52/82/84/87）
#   交付纪律与 calc/about 完全相同：**内核二进制里一个字节都不加**，只落 build64/recycle.elf，
#   由 tools/fontdemo_pack_win.py 装进系统卷的 /bin/recycle.elf（<= 64 KiB，老装载区上限）。
echo "==> ★ 第三十一批：/bin/recycle.elf（内核回收站窗口搬用户态；**不内嵌**内核）"
RECYCLE_DIR="$BUILD/uapps/recycle"
mkdir -p "$RECYCLE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/recycle.c -o "$RECYCLE_DIR/recycle.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/recycle.elf" $FONTDEMO_OBJS "$RECYCLE_DIR/recycle.o"
"$PY" - "$BUILD/recycle.elf" recycle <<'PYRECYCLE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYRECYCLE
echo "    /bin/recycle.elf = $(stat -c%s "$BUILD/recycle.elf") B（**不内嵌**：随 fontvol 装进系统卷）"
# ★ 本批（② 挡点解锁：回收站虚拟项 ui.desktop.icons 的 ring-3 读写通道 = 自有 ABI 54 recycle_virt）：
#   build64/rvirtprobe = 通道探针（user/apps/rvirtprobe.c）——**不进系统卷、不进内核**：
#   只由 tests/recycle_virt_ev.py 注入到临时盘副本的 /bin/rvirtprobe，再 `run /bin/rvirtprobe list` 取证。
#   为什么这样：本批只开通道、不搬回收站应用，系统卷内容一字不动（与 calc/about 那几批的卷交付不同）。
echo "==> ★ 本批：回收站虚拟项通道探针 build64/rvirtprobe（**不进系统卷**，仅测试夹具用）"
RVPROBE_DIR="$BUILD/uapps/rvirtprobe"
mkdir -p "$RVPROBE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/rvirtprobe.c -o "$RVPROBE_DIR/rvirtprobe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/rvirtprobe" $FONTDEMO_OBJS "$RVPROBE_DIR/rvirtprobe.o"
"$PY" - "$BUILD/rvirtprobe" rvirtprobe <<'PYRVPROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYRVPROBE
echo "    build64/rvirtprobe = $(stat -c%s "$BUILD/rvirtprobe") B（**不进系统卷**；由 tests/recycle_virt_ev.py 注入临时盘取证）"
# ★ 本批（② 挡点解锁：无切卷 syscall = 自有 ABI 55 vol）：
#   build64/volprobe = 通道探针（user/apps/volprobe.c）——**不进系统卷、不进内核**：
#   只由 tests/vol_switch_ev.py 注入到临时盘副本的 /bin/volprobe，再 `run /bin/volprobe D C` 取证。
#   为什么这样：本批只开通道、不搬应用，系统卷内容一字不动（与 rvirtprobe 同一条纪律）。
echo "==> ★ 本批：卷切换通道探针 build64/volprobe（**不进系统卷**，仅测试夹具用）"
VOLPROBE_DIR="$BUILD/uapps/volprobe"
mkdir -p "$VOLPROBE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/volprobe.c -o "$VOLPROBE_DIR/volprobe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/volprobe" $FONTDEMO_OBJS "$VOLPROBE_DIR/volprobe.o"
"$PY" - "$BUILD/volprobe" volprobe <<'PYVOLPROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYVOLPROBE
echo "    build64/volprobe = $(stat -c%s "$BUILD/volprobe") B（**不进系统卷**；由 tests/vol_switch_ev.py 注入临时盘取证）"
# ★ 本批（explorer 前置接口批）：expprobe = 接口探针（user/apps/expprobe.c）——**不进系统卷、不进内核**：
#   只由 tests/explorer_prep_ev.py 注入到临时盘副本的 /bin/expprobe，再 `run /bin/expprobe` 取证。
#   本批只开接口（ABI 55 op=3 info / ABI 56 dir_page / fd64 路径接受 UTF-8+空格），不搬 explorer、不扩表。
echo "==> ★ 本批：explorer 前置接口探针 build64/expprobe（**不进系统卷**，仅测试夹具用）"
EXPPROBE_DIR="$BUILD/uapps/expprobe"
mkdir -p "$EXPPROBE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/expprobe.c -o "$EXPPROBE_DIR/expprobe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/expprobe" $FONTDEMO_OBJS "$EXPPROBE_DIR/expprobe.o"
"$PY" - "$BUILD/expprobe" expprobe <<'PYEXPPROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYEXPPROBE
echo "    build64/expprobe = $(stat -c%s "$BUILD/expprobe") B（**不进系统卷**；由 tests/explorer_prep_ev.py 注入临时盘取证）"
# ★ 本批（explorer 跨窗口接口批 = 第三十四批）：crossprobe = 跨窗口接口探针（user/apps/crossprobe.c）——**不进系统卷、不进内核**：
#   只由 tests/explorer_cross_ev.py 注入到临时盘副本的 /bin/crossprobe，再 `run /bin/crossprobe <11 个坐标>` 取证。
#   本批只开接口（ABI 54 op=4 lookup / op=5 drop_file / wl 事件类型 9 / decor NOHIT / wm 抓取），不搬 explorer、不扩表。
echo "==> ★ 本批：explorer 跨窗口接口探针 build64/crossprobe（**不进系统卷**，仅测试夹具用）"
CROSSPROBE_DIR="$BUILD/uapps/crossprobe"
mkdir -p "$CROSSPROBE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/crossprobe.c -o "$CROSSPROBE_DIR/crossprobe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/crossprobe" $FONTDEMO_OBJS "$CROSSPROBE_DIR/crossprobe.o"
"$PY" - "$BUILD/crossprobe" crossprobe <<'PYCROSSPROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYCROSSPROBE
echo "    build64/crossprobe = $(stat -c%s "$BUILD/crossprobe") B（**不进系统卷**；由 tests/explorer_cross_ev.py 注入临时盘取证）"
# ★ 本批（P1 explorer ring-3 最小前置接口批 = 第三十六批）：p1probe = P1 接口探针（user/apps/p1probe.c）——**不进系统卷、不进内核**：
#   只由 tests/explorer_p1_ev.py 注入到临时盘副本的 /bin/p1probe，再 `elfrun bg /bin/p1probe` 取证。
#   本批只开接口（ABI 54 op=6 to_recycle / int 0x80 号 37 cfg_read），不搬 explorer、不扩表。
echo "==> ★ 本批：P1 explorer 前置接口探针 build64/p1probe（**不进系统卷**，仅测试夹具用）"
P1PROBE_DIR="$BUILD/uapps/p1probe"
mkdir -p "$P1PROBE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/p1probe.c -o "$P1PROBE_DIR/p1probe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/p1probe" $FONTDEMO_OBJS "$P1PROBE_DIR/p1probe.o"
"$PY" - "$BUILD/p1probe" p1probe <<'PYP1PROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYP1PROBE
echo "    build64/p1probe = $(stat -c%s "$BUILD/p1probe") B（**不进系统卷**；由 tests/explorer_p1_ev.py 注入临时盘取证）"
# ★ 本批（P2 用户态 GUI 工具箱/重写样板批 = 第三十七批）：p2probe = 工具箱样板（user/apps/p2probe.c + user/lib/utk.c）——**不进系统卷、不进内核**：
#   只由 tests/p2_toolkit_ev.py 注入到临时盘副本的 /bin/p2probe，再 `elfrun bg /bin/p2probe` 取证。
#   本批只落**用户态** GUI 工具箱（theme tokens / 圆角·描边·阴影 / 弹层·线·圆·文字 / 图标几何 / 双语串表），
#   0 行内核改动、0 新 ABI、不搬 explorer、不扩表；单变量开关 = user/lib/p2_64.h 的 EXPLORER_P2_CHANNEL。
echo "==> ★ 本批：P2 用户态 GUI 工具箱样板 build64/p2probe（**不进系统卷**，仅测试夹具用）"
P2PROBE_DIR="$BUILD/uapps/p2probe"
mkdir -p "$P2PROBE_DIR"
clang $EVSHM_UCFLAGS -c user/lib/utk.c -o "$P2PROBE_DIR/utk.o"
clang $EVSHM_UCFLAGS -c user/apps/p2probe.c -o "$P2PROBE_DIR/p2probe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/p2probe" $FONTDEMO_OBJS "$P2PROBE_DIR/utk.o" "$P2PROBE_DIR/p2probe.o"
"$PY" - "$BUILD/p2probe" p2probe <<'PYP2PROBE'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYP2PROBE
echo "    build64/p2probe = $(stat -c%s "$BUILD/p2probe") B（**不进系统卷**；由 tests/p2_toolkit_ev.py 注入临时盘取证）"


# ★ 第五十一批（terminal64 本体切片 3/4：引擎/格网/回滚/排版）：termeng = ring-3 终端文本引擎 + 自证窗口探针
#   （user/term/termeng.c + user/term/termmain.c + user/lib/utk.c）——**不进系统卷、不进内核**：
#   只由 tests/termeng_ev.py 注入到临时盘副本的 /bin/termeng，再 `elfrun bg /bin/termeng` 取证。
#   0 行内核改动、0 新 ABI（只用既有 15..21 wl / 13..14 shm / 34 text_raster）、不扩表、不动 FD64_PATH_MAX；
#   单变量开关 = user/term/termeng64.h 的 TERM_ENGINE_64（scratch/termeng_line.py on|off）。
echo "==> ★ 本批：ring-3 终端文本引擎 build64/termeng（**不进系统卷**，仅测试夹具用）"
TERMENG_DIR="$BUILD/uapps/termeng"
mkdir -p "$TERMENG_DIR"
clang $EVSHM_UCFLAGS -c user/lib/utk.c -o "$TERMENG_DIR/utk.o"
clang $EVSHM_UCFLAGS -c user/term/termeng.c -o "$TERMENG_DIR/termeng.o"
clang $EVSHM_UCFLAGS -c user/term/termmain.c -o "$TERMENG_DIR/termmain.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/termeng" $FONTDEMO_OBJS "$TERMENG_DIR/utk.o" "$TERMENG_DIR/termeng.o" "$TERMENG_DIR/termmain.o"
"$PY" - "$BUILD/termeng" termeng <<'PYTERMENG'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYTERMENG
echo "    build64/termeng = $(stat -c%s "$BUILD/termeng") B（**不进系统卷**；由 tests/termeng_ev.py 注入临时盘取证）"

# ★ 第五十二批（terminal64 本体切片 4/4 第一切片）：termwin = ring-3 终端窗口探针（窗口表面 + 键盘回调 + 自持 shell 会话）
#   （user/term/termwin.c + user/term/termeng.c + user/lib/utk.c）——**不进系统卷、不进内核**：
#   只由 tests/termwin_ev.py 注入到临时盘副本的 /bin/termwin，再 `elfrun bg /bin/termwin` 取证。
#   0 行内核改动、0 新 ABI（只用既有 Linux 号段 22/57/33/59/61/62/72 + wl 15..21/28/32/36 + 13..14 shm + 34 text_raster）、
#   不扩表、不动 FD64_PATH_MAX；默认 exec 切 /bin/term.elf 属 4/4 第二切片（见交接单 §3 断点）；
#   单变量开关 = user/term/termwin64.h 的 TERM_WIN_64（scratch/termwin_line.py on|off）。
echo "==> ★ 本批：ring-3 终端窗口探针 build64/termwin（**不进系统卷**，仅测试夹具用）"
TERMWIN_DIR="$BUILD/uapps/termwin"
mkdir -p "$TERMWIN_DIR"
clang $EVSHM_UCFLAGS -c user/lib/utk.c -o "$TERMWIN_DIR/utk.o"
clang $EVSHM_UCFLAGS -c user/term/termeng.c -o "$TERMWIN_DIR/termeng.o"
clang $EVSHM_UCFLAGS -c user/term/termwin.c -o "$TERMWIN_DIR/termwin.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/termwin" $FONTDEMO_OBJS "$TERMWIN_DIR/utk.o" "$TERMWIN_DIR/termeng.o" "$TERMWIN_DIR/termwin.o"
"$PY" - "$BUILD/termwin" termwin <<'PYTERMWIN'
import struct, sys
path, name = sys.argv[1], sys.argv[2]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % name
e_phoff, = struct.unpack_from("<Q", d, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 54)
LO, HI = 0x100000000, 0x100010000
entry, = struct.unpack_from("<Q", d, 24)
nload = 0
first_off = None
segs = []
for i in range(e_phnum):
    poff = e_phoff + i * e_phentsize
    ptype, = struct.unpack_from("<I", d, poff)
    p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<QQQQQQ", d, poff + 8)
    if ptype == 3:
        raise SystemExit("ERROR: %s 出现 PT_INTERP（内核只做静态装载）" % name)
    if ptype == 2:
        raise SystemExit("ERROR: %s 出现 PT_DYNAMIC（静态链接不该有）" % name)
    if ptype != 1:
        continue
    nload += 1
    if first_off is None:
        first_off, first_filesz = p_offset, p_filesz
    assert p_memsz >= p_filesz and p_offset + p_filesz <= len(d), "%s 段文件范围越界" % name
    assert LO <= p_vaddr and p_vaddr + p_memsz <= HI, "%s PT_LOAD 越出装载区（va=0x%x memsz=0x%x）" % (name, p_vaddr, p_memsz)
    assert (p_vaddr + p_memsz + 0xFFF) & ~0xFFF <= HI, "%s PT_LOAD 页对齐后压到用户栈区" % name
    segs.append((p_vaddr, p_memsz))
assert nload and any(va <= entry < va + msz for va, msz in segs), "%s 入口不在任何 PT_LOAD 内" % name
assert first_off == 0 and e_phoff + e_phnum * e_phentsize <= first_filesz, "%s 程序头表不在首个 PT_LOAD 内" % name
assert len(d) <= 65536, "%s 超过 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限）" % name
print("    %s.elf 自检 OK：entry=0x%x phnum=%d segs=%d size=%d B" % (name, entry, e_phnum, nload, len(d)))
PYTERMWIN
echo "    build64/termwin = $(stat -c%s "$BUILD/termwin") B（**不进系统卷**；由 tests/termwin_ev.py 注入临时盘取证）"

echo "==> ★ A4-5：信号投递演示程序（user/apps/sig64_demo.c -> build64/sig64.elf -> **卷交付**）"
# 交付方式与 /evshm.elf 完全同构（复用同一批 user/lib 目标文件 EVSHM_OBJS，只是多编一个 .c）：
# 静态 ELF64（链接脚本 user/apps/evshm_demo.ld）-> **不内嵌内核**；
# 交付 = 系统卷 /sig64.elf（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检），
# 空夹具盘由"原始区"兜底；启动期由 kernel64.cpp 的 sig64_demo64() 保证它装进系统卷再以
# **真进程**跑（它要 fork + signal + wait4 + 用户态异常，blob 路径没有进程上下文）。
# 体积记账（本批）：这份 blob 已**不在** kernel64_os.bin 里。
SIG64_DIR="$BUILD/uapps/sig64"
mkdir -p "$SIG64_DIR"
clang $EVSHM_UCFLAGS -c user/apps/sig64_demo.c -o "$SIG64_DIR/sig64_demo.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/sig64.elf" $EVSHM_OBJS "$SIG64_DIR/sig64_demo.o"
echo "    演示程序（卷交付）：$BUILD/sig64.elf = $(stat -c%s "$BUILD/sig64.elf") B（静态 ELF64；kernel64.cpp 保证它在系统卷 /sig64.elf 里）"
echo "==> ★ v0.4.9：SIGPIPE 端到端自证程序（user/apps/epipe.c -> build64/epipe.elf -> **卷交付**）"
# 为什么单开一个程序：v0.4.8 的内核已经在"读端全关的写路径"上置了 SIGPIPE 未决位，但验收
# 一直卡在**造不出 EPIPE 现场**上（那份夹具盘没有 VimtuFS2 卷 -> 没有 /bin/shell.bin -> `sh`
# 起不来 -> `yes | head -1` 跑不了）。单进程自己关掉读端再写，是同一件事的最小现场。
# 交付 = 系统卷 /epipe.elf（tools/demo_pack_win.py 写入 + 逐字节回读），终端 `run /epipe.elf`。
EPIPE_DIR="$BUILD/uapps/epipe"
mkdir -p "$EPIPE_DIR"
clang $EVSHM_UCFLAGS -c user/apps/epipe.c -o "$EPIPE_DIR/epipe.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/epipe.elf" $EVSHM_OBJS "$EPIPE_DIR/epipe.o"
echo "    /epipe.elf = $(stat -c%s "$BUILD/epipe.elf") B（静态 ELF64；交付 = 系统卷 /epipe.elf）"
$NASM -f bin user/hello64.asm -o "$BUILD/hello64.bin"
"$PY" tools/make_vap.py "$BUILD/hello64.bin" "$BUILD/hello.vap" hello
echo "    /hello.vap = $(stat -c%s "$BUILD/hello.vap") B（**不内嵌**：交付 = 系统卷 /hello.vap）"

echo "==> 真正的 ELF64 可执行程序（nasm -f elf64 -> ld.lld -T；交付 = 系统卷 /hello.elf）"
# user/hello_elf64.asm 是 ring3 程序，用 **syscall 指令**（Linux ABI）与内核通信；
# user/hello_elf64.ld 把映像钉在用户窗口（4GiB 起、低于 USER64_STACK_VA64）——
# elf64.cpp 会拒绝越出用户窗口的 PT_LOAD，所以链接地址不能随便放。
# ★ 本批：**不内嵌内核**（安装介质不带 ELF64 加载器，系统内核也不再带它的字节）；
# 空夹具盘由"原始区"兜底（见 kernel/demo64.h）。
$NASM -f elf64 user/hello_elf64.asm -o "$BUILD/hello_elf64.o"
$LD -m elf_x86_64 -T user/hello_elf64.ld -o "$BUILD/hello.elf" "$BUILD/hello_elf64.o"
echo "    /hello.elf = $(stat -c%s "$BUILD/hello.elf") B（**不内嵌**：交付 = 系统卷 /hello.elf）"
echo "==> spin64：长命用户程序（终端 proc run 用；任务管理器进程页 / proc64 kill 的验证目标）"
# user/spin64.asm 打印 pid 后每 1 秒 nanosleep，永不退出；★ 本批：**不内嵌内核** ——
# 交付 = 系统卷 /spin.elf（tools/demo_pack_win.py 写入）；空夹具盘由"原始区"兜底，
# terminal64.cpp 的 `proc run spin` 与启动期 slotreuse 演示共用这一份。
$NASM -f elf64 user/spin64.asm -o "$BUILD/spin64.o"
$LD -m elf_x86_64 --strip-all -T user/hello_elf64.ld -o "$BUILD/spin64.elf" "$BUILD/spin64.o"
echo "    /spin.elf = $(stat -c%s "$BUILD/spin64.elf") B（**不内嵌**：交付 = 系统卷 /spin.elf）"

echo "==> filedemo64：ring3 读文件演示（open /t.txt -> read -> write；交付 = 系统卷 /filedemo.elf）"
# user/filedemo64.asm 用 syscall 指令走 Linux ABI：open(2)/read(0)/write(1)/close(3)/exit(60)。
# terminal64.cpp 开终端时保证它在卷里（终端 `run filedemo` 即可跑；批次 B 的 syscall
# open/read/close 接真 FD 层的证据）。
$NASM -f elf64 user/filedemo64.asm -o "$BUILD/filedemo64.o"
$LD -m elf_x86_64 --strip-all -T user/hello_elf64.ld -o "$BUILD/filedemo64.elf" "$BUILD/filedemo64.o"
echo "    /filedemo.elf = $(stat -c%s "$BUILD/filedemo64.elf") B（**不内嵌**：交付 = 系统卷 /filedemo.elf）"

echo "==> AP 跳板（SMP：nasm 平铺二进制 -> objcopy 嵌入**系统内核**）"
# kernel/ap_trampoline64.asm 由 BSP 原字节拷到物理 0x8000，再由 SIPI（向量 0x08）拉起 AP：
#   nasm -f bin 直接出平铺二进制（按 [org 0x8000] 汇编，**不是**位置无关，见文件顶部说明）
#   -> objcopy 变 elf64 目标 -> 只链进系统内核（安装介质不跑 SMP，不链 smp64.o）。
#   符号名由 objcopy 按输入路径生成：_binary_build64_ap_trampoline64_bin_start/_end。
$NASM -f bin kernel/ap_trampoline64.asm -o "$BUILD/ap_trampoline64.bin"
$OBJCOPY -I binary -O elf64-x86-64 -B i386:x86-64 "$BUILD/ap_trampoline64.bin" "$BUILD/ap_trampoline64.o"
cp "$BUILD/ap_trampoline64.o" "$BUILD/os/ap_trampoline64.o"
echo "    AP 跳板 = $(stat -c%s "$BUILD/ap_trampoline64.bin") 字节（按 0x8000 汇编）"
# ★ 本批（演示程序搬进系统卷）：不再有 user_fbdemo64.o —— 汇编版 fbdemo 的字节也走
#   /bin/fbdemo64.bin（构建期装卷；VIMTU_USER_FBDEMO=asm 时内核从"原始区"取它来跑）。
#   所以系统内核的链接行里这一项恒为空（保留变量名让链接行读起来还是同一套结构）。
ASM_FBDEMO_OBJ=""
echo "==> ★ 本批：演示程序 blob 打包（原始区 + 内核偏移表；内核里只有元数据，0 字节本体）"
# 顺序：所有演示 blob 都已编完（上面）-> 拼"原始区"（dd 进 system.img 的内核区尾部）+ 生成
# kernel/demo64.h 需要的偏移表 -> 编译 kernel/demo64.cpp。
# ★ 只有这一个目标文件需要 -I"$BUILD"（它 include 构建期生成的 demo64_blobtab.h）。
"$PY" tools/demo_pack_win.py --build "$BUILD" \
      --raw "$BUILD/demo64_raw.bin" --header "$BUILD/demo64_blobtab.h"
$CXX -c kernel/demo64.cpp -o "$BUILD/demo64.o" $CXXFLAGS -I"$BUILD"
echo "      kernel/demo64.cpp -> $BUILD/demo64.o（路径/偏移/长度表；blob 本体 0 字节）"

echo "==> 链接两个内核"
$LD -m elf_x86_64 -o "$BUILD/kernel64.elf"    kernel/linker64.ld "$BUILD"/rand64.o "$BUILD"/kernel64.o "$BUILD"/console64.o "$BUILD"/x86_64.o \
    "$BUILD"/fb.o "$BUILD"/font.o "$BUILD"/input.o "$BUILD"/input64.o "$BUILD"/mem64.o "$BUILD"/ata64.o "$BUILD"/part64.o "$BUILD"/setup64.o "$BUILD"/sha512_64.o "$BUILD"/crypt_sha512_64.o \
    "$BUILD"/fat64.o "$BUILD"/fs64.o "$BUILD"/iso9660_64.o "$BUILD"/drive64.o \
    "$BUILD"/bootx64_efi.o "$BUILD"/uefi64_bin.o \
    "$BUILD"/hwinfo64.o "$BUILD"/acpi64.o "$BUILD"/edid64.o "$BUILD"/sysfs64.o "$BUILD"/vfs64.o "$BUILD"/fd64.o "$BUILD"/usermode64.o "$BUILD"/syscall64.o "$BUILD"/kpti64.o "$BUILD"/sig64.o "$BUILD"/pci64.o \
    "$BUILD"/ahci64.o "$BUILD"/nvme64.o "$BUILD"/hwui64.o "$BUILD"/hda64_stub64.o "$BUILD"/gpu64_stub64.o \
    "$BUILD"/virtio_gpu64.o \
    "$BUILD"/display64.o \
    "$BUILD"/entry64.o "$BUILD"/isr_stubs64.o "$BUILD"/switch64.o "$BUILD"/syscall_entry64.o "$BUILD"/kpti_blob64.o \
    "$BUILD"/flock64.o \
    "$BUILD"/mt64.o "$BUILD"/futex64.o \
    "$BUILD"/demo64.o "$BUILD"/font_*_z.o "$BUILD"/icon_start_mini.o
$OBJCOPY -O binary "$BUILD/kernel64.elf" "$BUILD/kernel64.bin"

$LD -m elf_x86_64 -o "$BUILD/kernel64_os.elf" kernel/linker64.ld "$BUILD/os"/rand64.o "$BUILD/os"/kernel64.o "$BUILD/os"/console64.o "$BUILD/os"/x86_64.o \
    gui_rs/gui_rs.o \
    "$BUILD/os"/fb.o "$BUILD/os"/font.o "$BUILD/os"/fontcfg64.o "$BUILD/os"/input.o "$BUILD/os"/input64.o "$BUILD/os"/mem64.o \
    "$BUILD/os"/hwinfo64.o "$BUILD/os"/acpi64.o "$BUILD/os"/edid64.o "$BUILD/os"/sysfs64.o "$BUILD/os"/vfs64.o "$BUILD/os"/store64.o "$BUILD/os"/ata64.o "$BUILD/os"/apic64.o "$BUILD/os"/display64.o "$BUILD/os"/fd64.o "$BUILD/os"/usermode64.o "$BUILD/os"/syscall64.o "$BUILD/os"/kpti64.o "$BUILD/os"/sig64.o "$BUILD/os"/pci64.o "$BUILD/os"/gpu64.o "$BUILD/os"/vmware64.o "$BUILD/os"/intel_gpu64.o \
    "$BUILD/os"/sock64.o \
    "$BUILD/os"/fat64.o "$BUILD/os"/fs64.o "$BUILD/os"/iso9660_64.o "$BUILD/os"/ahci64.o "$BUILD/os"/nvme64.o "$BUILD/os"/hwui64.o "$BUILD/os"/drive64.o \
    "$BUILD/os"/virtio_gpu64.o "$BUILD/os"/vgpu3d64.o \
    "$BUILD/os"/gui64.o "$BUILD/os"/calc64.o "$BUILD/os"/mines64.o \
    "$BUILD/os"/terminal64.o "$BUILD/os"/settings64.o "$BUILD/os"/taskmgr64.o "$BUILD/os"/explorer64.o "$BUILD/os"/notepad64.o \
    "$BUILD/os"/vimtufiles64.o \
    "$BUILD/os"/sysstate64.o "$BUILD/os"/config64.o "$BUILD/os"/session64.o "$BUILD/os"/panic64.o \
    "$BUILD/os"/theme64.o "$BUILD/os"/gfx64.o "$BUILD/os"/img64.o \
    "$BUILD/os"/locklogin64.o "$BUILD/os"/userdb64.o "$BUILD/os"/sha512_64.o "$BUILD/os"/crypt_sha512_64.o \
    "$BUILD/os"/wl64.o "$BUILD/os"/drm64.o \
    "$BUILD/os"/startmenu64.o "$BUILD/os"/panels64.o "$BUILD/os"/desktopops64.o "$BUILD/os"/dockmenu64.o \
    "$BUILD/os"/icons64.o "$BUILD/os"/trash64.o "$BUILD/os"/deskdir64.o "$BUILD/os"/iso64.o \
    "$BUILD/os"/preload64.o "$BUILD/os"/update64.o \
    "$BUILD"/entry64.o "$BUILD"/isr_stubs64.o "$BUILD"/switch64.o "$BUILD"/syscall_entry64.o "$BUILD"/kpti_blob64.o "$BUILD/os"/task64.o \
    "$BUILD/os"/app64.o "$BUILD/os"/elf64.o "$BUILD/os"/proc64.o \
    "$BUILD/os"/r3drv64.o \
    "$BUILD/os"/ext4vol64.o \
    "$BUILD/os"/e1000_64.o "$BUILD/os"/net64.o "$BUILD/os"/netraw64.o "$BUILD/os"/usb64.o "$BUILD/os"/xhci64.o "$BUILD/os"/ehci64.o "$BUILD/os"/hda64.o \
    "$BUILD/os"/smp64.o "$BUILD/os"/ap_trampoline64.o \
    "$BUILD/os"/flock64.o \
    "$BUILD/os"/mt64.o "$BUILD/os"/futex64.o \
    "$BUILD"/demo64.o "$BUILD/os"/font_*_z.o "$BUILD/os"/icon_start_mini.o \
    "$BUILD/os"/kaisi_png.o
$OBJCOPY -O binary "$BUILD/kernel64_os.elf" "$BUILD/kernel64_os.bin"

KBSZ=$(stat -c%s "$BUILD/kernel64.bin")
OSSZ=$(stat -c%s "$BUILD/kernel64_os.bin")
LDSZ=$(stat -c%s "$BUILD/loader64.bin")
echo "Build OK. 安装程序内核 = ${KBSZ} bytes, 系统内核 = ${OSSZ} bytes, loader = ${LDSZ} bytes"

if [ "$LDSZ" -gt $((LOADER_SECTORS * 512)) ]; then
    echo "ERROR: loader64.bin = $LDSZ B 超过 Stage 2 容量 $((LOADER_SECTORS * 512)) B（$LOADER_SECTORS 扇区 = 32KB）" >&2
    exit 1
fi
if [ "$KBSZ" -gt "$KERNEL_MEDIA_MAX_BYTES" ]; then
    echo "ERROR: 安装程序内核 $KBSZ B 超过介质内核上限 $KERNEL_MEDIA_MAX_BYTES B（/BOOT/KERNEL64.BIN 补零上限）" >&2
    exit 1
fi
if [ "$KBSZ" -gt $((KERNEL_SECTORS * 512)) ]; then echo "ERROR: 安装程序内核超出内核区" >&2; exit 1; fi
if [ "$OSSZ" -gt $((KERNEL_SECTORS * 512)) ]; then
    echo "ERROR: 系统内核 $OSSZ B 超出 15MiB 内核容量（$((KERNEL_SECTORS * 512)) B）" >&2
    exit 1
fi

# ---- ★ v0.9.31 断言 A：内核映像（含 .bss，fb 的 33MB 后备缓冲在里面）不许顶到载荷暂存区 ----
#   为什么必须在构建期查：__bss_end 只会随内核变大而上移，载荷暂存区固定 0x04000000；
#   一旦越线，安装介质内核清 BSS 时会把载荷抹成 0（表现为"装完的盘内容全 0"），
#   而这类事故在内核日志里一个字都不会留。所以用 nm 读出 __bss_end 当闸门。
BSSEND=$(nm "$BUILD/kernel64_os.elf" | awk '$3=="__bss_end"{print $1}' | head -1)
if [ -z "$BSSEND" ]; then echo "ERROR: 读不到 __bss_end（nm 输出异常）" >&2; exit 1; fi
BSSEND_PA=$(( 0x$BSSEND - 0xFFFFFFFF80000000 ))
PAYLOAD_PHYS=$((0x04000000))
if [ "$BSSEND_PA" -gt "$PAYLOAD_PHYS" ]; then
    echo "ERROR: 内核映像上界 $BSSEND_PA B 越过载荷暂存区 $PAYLOAD_PHYS（安装介质会踩载荷）" >&2
    exit 1
fi
echo "    内核映像上界（__bss_end 物理） = $BSSEND_PA B；载荷暂存区 $PAYLOAD_PHYS B；余量 $((PAYLOAD_PHYS - BSSEND_PA)) B"

# ---- ★ v0.9.31 断言 B：loader 只读内核真实大小（回填 'KSNT' 槽，两个内核里取大的）----
#   为什么要回填：容量 15MiB 但系统内核实际只有 ~3MB，读满会白读 12MB（BIOS 下约 1 秒）。
#   为什么取 max(KBSZ, OSSZ)：同一份 loader64.bin 既装进 system.img 的 LBA 1..64（读的是
#   系统内核），也装进 ISO（读的是安装程序内核）。读多几扇区无害（落到内核 .bss 会被清），
#   读少会截断内核 -> 拿着小的那个去回填就是随机崩溃。
KERN_READ_SECTORS=$(( (KBSZ > OSSZ ? KBSZ : OSSZ) + 511 ))
KERN_READ_SECTORS=$(( KERN_READ_SECTORS / 512 ))
"$PY" tools/loader_patch64.py "$BUILD/loader64.bin" "$KERN_READ_SECTORS"

# ==================== ★ 可选目标：UEFI 运行期 CR3 实验内核 ====================
# 只在显式要求时编（默认构建的两个内核 / 安装介质 / ISO 字节都不受影响）：
#     bash build64.sh --cr3exp          或      VIMTU_BUILD_CR3EXP=1 bash build64.sh
# 产出 build64/kernel64_os_cr3exp.bin（tests/uefi_cr3_experiment_test.py 默认找这个名字），
# 否则该脚本没有实验内核会 SKIP 成 checks=0 的空 PASS（不是真跑过）。
# 做法：只把**引用该宏的 3 个文件**（kernel64.cpp / proc64.cpp / usermode64.cpp ——
# 见 kernel/*.cpp 里的 `#if defined(PROC64_UEFI_CR3_EXPERIMENT)`）用额外宏重编到
# build64/cr3exp/，其余目标文件复用本次构建的 build64/os/*.o 重新链接。
if [ "${VIMTU_BUILD_CR3EXP:-0}" = "1" ] || [ "$1" = "--cr3exp" ]; then
    echo "==> 可选目标：UEFI 运行期 CR3 实验内核（-DPROC64_UEFI_CR3_EXPERIMENT=1）"
    mkdir -p "$BUILD/cr3exp"
    CXXFLAGS_CR3EXP="$CXXFLAGS -DPROC64_UEFI_CR3_EXPERIMENT=1"
    for src in kernel/kernel64.cpp kernel/proc64.cpp kernel/usermode64.cpp; do
        base="$(basename "${src%.cpp}")"
        $CXX -c "$src" -o "$BUILD/cr3exp/$base.o" $CXXFLAGS_CR3EXP
        echo "      $src -> $BUILD/cr3exp/$base.o"
    done
    $LD -m elf_x86_64 -o "$BUILD/kernel64_os_cr3exp.elf" kernel/linker64.ld \
        "$BUILD/cr3exp/kernel64.o" "$BUILD/os"/console64.o "$BUILD/os"/x86_64.o \
        gui_rs/gui_rs.o \
        "$BUILD/os"/fb.o "$BUILD/os"/font.o "$BUILD/os"/fontcfg64.o "$BUILD/os"/input.o "$BUILD/os"/input64.o "$BUILD/os"/mem64.o \
        "$BUILD/os"/hwinfo64.o "$BUILD/os"/acpi64.o "$BUILD/os"/edid64.o "$BUILD/os"/sysfs64.o "$BUILD/os"/vfs64.o "$BUILD/os"/store64.o "$BUILD/os"/ata64.o "$BUILD/os"/apic64.o "$BUILD/os"/display64.o "$BUILD/os"/fd64.o "$BUILD/cr3exp/usermode64.o" "$BUILD/os"/syscall64.o "$BUILD/os"/kpti64.o "$BUILD/os"/sig64.o "$BUILD/os"/pci64.o "$BUILD/os"/gpu64.o "$BUILD/os"/vmware64.o "$BUILD/os"/intel_gpu64.o \
        "$BUILD/os"/fat64.o "$BUILD/os"/fs64.o "$BUILD/os"/iso9660_64.o "$BUILD/os"/ahci64.o "$BUILD/os"/nvme64.o "$BUILD/os"/hwui64.o "$BUILD/os"/drive64.o \
        "$BUILD/os"/virtio_gpu64.o "$BUILD/os"/vgpu3d64.o \
        "$BUILD/os"/gui64.o "$BUILD/os"/calc64.o "$BUILD/os"/mines64.o \
        "$BUILD/os"/terminal64.o "$BUILD/os"/settings64.o "$BUILD/os"/taskmgr64.o "$BUILD/os"/explorer64.o "$BUILD/os"/notepad64.o \
        "$BUILD/os"/vimtufiles64.o \
        "$BUILD/os"/sysstate64.o "$BUILD/os"/config64.o "$BUILD/os"/session64.o "$BUILD/os"/panic64.o \
        "$BUILD/os"/theme64.o "$BUILD/os"/gfx64.o "$BUILD/os"/img64.o \
        "$BUILD/os"/locklogin64.o "$BUILD/os"/userdb64.o "$BUILD/os"/sha512_64.o "$BUILD/os"/crypt_sha512_64.o \
        "$BUILD/os"/startmenu64.o "$BUILD/os"/panels64.o "$BUILD/os"/desktopops64.o "$BUILD/os"/dockmenu64.o \
        "$BUILD/os"/icons64.o "$BUILD/os"/trash64.o "$BUILD/os"/deskdir64.o "$BUILD/os"/iso64.o \
        "$BUILD/os"/preload64.o "$BUILD/os"/update64.o \
        "$BUILD"/entry64.o "$BUILD"/isr_stubs64.o "$BUILD"/switch64.o "$BUILD"/syscall_entry64.o "$BUILD"/kpti_blob64.o "$BUILD/os"/task64.o \
        "$BUILD/os"/app64.o "$BUILD/os"/elf64.o "$BUILD/cr3exp/proc64.o" \
        "$BUILD/os"/wl64.o "$BUILD/os"/drm64.o \
        "$BUILD/os"/smp64.o "$BUILD/os"/ap_trampoline64.o \
        "$BUILD"/demo64.o "$BUILD/os"/font_*_z.o "$BUILD/os"/icon_start_mini.o \
        "$BUILD/os"/kaisi_png.o    # 图标包已外置（原始区 + 系统卷），不再是内嵌对象
    $OBJCOPY -O binary "$BUILD/kernel64_os_cr3exp.elf" "$BUILD/kernel64_os_cr3exp.bin"
    echo "实验内核 OK. $BUILD/kernel64_os_cr3exp.bin = $(stat -c%s "$BUILD/kernel64_os_cr3exp.bin") bytes"
fi

echo "==> 组装系统镜像载荷 system.img（$SYS_SECTORS 扇区）"
dd if=/dev/zero of="$BUILD/system.img" bs=512 count="$SYS_SECTORS" status=none
dd if="$BUILD/boot.bin"        of="$BUILD/system.img" conv=notrunc status=none
dd if="$BUILD/loader64.bin"    of="$BUILD/system.img" seek=1 conv=notrunc status=none
dd if="$BUILD/kernel64_os.bin" of="$BUILD/system.img" seek="$KERNEL_LBA" conv=notrunc status=none

# ---- 演示程序 blob 的"原始区"（见 kernel/demo64.h / tools/demo_pack_win.py）----
#   ★ v0.9.31 起原始区**离开内核容量的范围**：内核拿满 15MiB（LBA 65..30784），
#     原始区紧跟其后（LBA 30785..32583，1,799 扇区 = 920,911 B）。这解决了一个老矛盾：
#     以前"内核预算 = (原始区起点-9)*512"，blob 一多就把内核挤小，每批都得先搬原始区。
#   内核 .bss（fb 的 33MB 后备缓冲）盖住了这段物理地址，所以 kernel/demo64.cpp 是
#   **按 LBA 用 ata64_read 现读**（读一次缓存），不依赖"loader 平铺进内存的那份"。
#   内核二进制里只有路径/偏移/长度表（0 字节 blob 本体）。
#   两道断言：内核二进制不许压到原始区起点（= 容量闸门）；原始区不许越出预留扇区数。
DEMO64_RAW_LBA=$RAW_LBA
DEMO64_RAW_BYTES=$(stat -c%s "$BUILD/demo64_raw.bin")
KERNEL_OS_SECTORS=$(( (OSSZ + 511) / 512 ))
DEMO64_RAW_SECTORS=$(( (DEMO64_RAW_BYTES + 511) / 512 ))
if [ "$(( KERNEL_LBA + KERNEL_OS_SECTORS ))" -gt "$DEMO64_RAW_LBA" ]; then
    echo "ERROR: 系统内核（$OSSZ B = $KERNEL_OS_SECTORS 扇区）压到原始区起点（LBA $DEMO64_RAW_LBA）—— 15MiB 容量已用满" >&2
    exit 1
fi
if [ "$DEMO64_RAW_SECTORS" -gt "$RAW_SECTORS" ]; then
    echo "ERROR: 原始区 $DEMO64_RAW_BYTES B（$DEMO64_RAW_SECTORS 扇区）超出预留 $RAW_SECTORS 扇区" >&2
    echo "       修法：同时改 kernel/memlayout64.h 的 ML64_RAW_SECTORS 与本脚本的 RAW_SECTORS（PART_BOOT_SECS 会跟着动）" >&2
    exit 1
fi
dd if="$BUILD/demo64_raw.bin" of="$BUILD/system.img" seek="$DEMO64_RAW_LBA" conv=notrunc status=none
echo "    原始区：$DEMO64_RAW_BYTES B（$DEMO64_RAW_SECTORS/$RAW_SECTORS 扇区）-> system.img LBA $DEMO64_RAW_LBA 起"
echo "    内核容量：$((KERNEL_SECTORS * 512)) B，实用 $OSSZ B（余量 $((KERNEL_SECTORS * 512 - OSSZ)) B）"

# ---- ★ 本批（预算收口）：图标包的**字节一个都不在内核里**（原始区 blob + 系统卷文件两条来源）。----
#      改动史：① 最早放"内核区尾部 LBA 7497..8008"-> ② A4-2a 改成内嵌系统内核（49,192 B，换来内核区
#      从 7,488 扇区放宽到 8,000 扇区）-> ③ **本批**：内嵌那 49 KB 就是越线元凶（实测余量 648,928 B
#      < R=655,360 B），于是改成"原始区 blob + 系统卷 /etc/iconpack.bin"，内核净减 49,192 B。
#      两道断言仍然保留（把"内核不许越界"钉死）：
#        ① 包字节不能超过 icons64.h 的 ICON64_PACK_MAX_SECTORS 上限（卷里那份的大小上限）；
#        ② 系统内核不能长过内核容量（LBA 65..30784 = 15MiB）。
ICONPACK_BYTES=$(stat -c%s "$RES/iconpack.bin")
ICONPACK_SECTORS=$(( (ICONPACK_BYTES + 511) / 512 ))
KERNEL_OS_SECTORS=$(( (OSSZ + 511) / 512 ))
#
# ★ v0.5.0 修（真缺陷）：ICONPACK_MAX_SECTORS 一直**没有赋值** —— `[ "$X" -gt "" ]` 让 bash 报
#   "line 925: [: : integer expected" 并把 if 判成假，于是"图标包不能超过卷里那份上限"这条断言
#   **静默失效**（构建日志里一直有这行报错，但没人管）。值从唯一真源 kernel/icons64.h 取，
#   不在脚本里写死第二份。
ICONPACK_MAX_SECTORS=$(sed -n 's/^#define[[:space:]]*ICON64_PACK_MAX_SECTORS[[:space:]]*\([0-9][0-9]*\).*/\1/p' kernel/icons64.h | head -1)
if [ -z "$ICONPACK_MAX_SECTORS" ]; then
    echo "ERROR: 从 kernel/icons64.h 取不到 ICON64_PACK_MAX_SECTORS（断言不能静默失效）" >&2
    exit 1
fi
KERNEL_AREA_BYTES=$(( KERNEL_SECTORS * 512 ))
if [ "$ICONPACK_SECTORS" -gt "$ICONPACK_MAX_SECTORS" ]; then
    echo "ERROR: 图标包 $ICONPACK_BYTES B（$ICONPACK_SECTORS 扇区）超过 icons64.h 的 ICON64_PACK_MAX_SECTORS=$ICONPACK_MAX_SECTORS" >&2
    exit 1
fi
if [ "$KERNEL_OS_SECTORS" -gt "$KERNEL_SECTORS" ]; then
    echo "ERROR: 系统内核（$OSSZ B = $KERNEL_OS_SECTORS 扇区）超出内核区 $KERNEL_SECTORS 扇区（$KERNEL_AREA_BYTES B）" >&2
    exit 1
fi
KERNEL_FREE_BYTES=$((KERNEL_AREA_BYTES - OSSZ))
echo "    内核区（图标包外置后）：LBA $KERNEL_LBA..$((KERNEL_LBA + KERNEL_SECTORS - 1)) = $KERNEL_SECTORS 扇区 = $KERNEL_AREA_BYTES B 全部可用；"
echo "                            系统内核 $OSSZ B / $KERNEL_OS_SECTORS 扇区（余 $((KERNEL_AREA_BYTES - OSSZ)) B；改动前上限 7,488 扇区 = $((7488 * 512)) B）"
echo "    图标包：$ICONPACK_BYTES B（$ICONPACK_SECTORS 扇区）**内核里 0 字节** -> 原始区 blob + 系统卷 /etc/iconpack.bin（运行期 src=vfs）"
echo "                            系统内核 3,436,080 B -> $OSSZ B；余量 $KERNEL_FREE_BYTES B = $((KERNEL_FREE_BYTES / 1024)) KiB（本批目标 ≥ 750 KiB = 768,000 B）"

# ★ 本批的硬证据：18 份演示 blob 在**两份内核二进制**里都搜不到
#   （搬移是不是"真搬"就看这一条：哪天有人把 blob 塞回内核，这里必红）。
#   ★ 探针选择器 = tools/probe64.py（**共享探针**）：它排除了"两份二进制共享的公共数据表"
#   造成的**假命中**（实测 build64/gzip 偏移 21856 的 64 B 是标准 CRC-32 表的一段，而内核
#   链接进来的 build64/os/vfs64.o 里有一模一样的 1037 B —— 旧门禁在这里假红、把构建卡死）。
#   判据见 tools/probe64.py 头部注释：⓪整份 ①不在内核 ②不在合法链接对象里 ③无候选即泄漏 ④连续 1056 B 块。
"$PY" - <<'PYDEMO64'
import glob, importlib.util, os, sys
spec = importlib.util.spec_from_file_location("demo_pack_win", "tools/demo_pack_win.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
spec2 = importlib.util.spec_from_file_location("probe64", "tools/probe64.py")
p64 = importlib.util.module_from_spec(spec2)
spec2.loader.exec_module(p64)
bad = 0
for label, kp, objs in (("kernel64.bin（安装程序内核）", "build64/kernel64.bin",
                         sorted(set(glob.glob("build64/*.o")))),
                        ("kernel64_os.bin（系统内核）", "build64/kernel64_os.bin", None)):
    print("    内核 %s：" % label)
    gate = p64.Gate(kp, objs)        # objs=None -> 默认 = build64/os/*.o + build64/*.o + gui_rs/gui_rs.o
    for _path, name, _mode in m.BLOBS:
        gate.check(os.path.join("build64", name))
    bad |= gate.bad
raise SystemExit(1 if bad else 0)
PYDEMO64

echo "==> ★ A4-1：带 /bin/shell.bin 的演示盘 + \"内核里没有 shell 字节\"断言"
# system.img 已经装好 -> 把它 + MBR + 主分区（= 带 /bin/shell.bin 的 VimtuFS2 v4 卷）拼成
# 一块能直接启动的盘：build64/sysdisk.img（验收脚本 tests/sh64_test.py 也用它做夹具）。
# ★ A4-2b / A4-4：造盘 = **多步串起来**（每步都逐字节回读自检，谁都不重写别人那棵树）：
#   1) tools/tcc_pack_win.py：同一块卷里装进 /bin/tcc（驱动）、/lib/tcc.bin（tcc 本体）、
#      /tcc/**（libtcc1.a + 系统头 + crt/libc）、/tcc/demo/*.c、/hello（宿主版 tcc 产物）；
#   2) tools/lua_pack_win.py：在那块卷上再加 /bin/lua + /lib/lua.bin + /tcc/demo/*.lua（★ A4-4a）；
#   3) tools/gzip_pack_win.py：再加 /bin/gzip + /bin/gunzip + /tcc/demo/big1m.txt（★ A4-4c），
#      最后由它拼出完整演示盘 build64/sysdisk.img。
#   卷内容与 A4-1 完全兼容（/bin/shell.bin + /etc/sh64hello.txt + /tmp），shell 部分逐字节同前。
"$PY" tools/tcc_pack_win.py --shell "$BUILD/shell.bin" --bin-tcc "$BUILD/tcc" --tcc "$BUILD/tcc.bin" \
      --stage "$BUILD/tcc_stage" --hello "$BUILD/tcc_demo_hello" --demo-dir user/apps/tcc \
      --vol "$BUILD/tccvol.img"
"$PY" tools/lua_pack_win.py --vol-in "$BUILD/tccvol.img" --vol-out "$BUILD/luavol.img" \
      --drv "$BUILD/lua" --bin "$BUILD/lua.bin" --demo-dir user/lua/demo --probe "$BUILD/a44probe"
"$PY" tools/gzip_pack_win.py --vol-in "$BUILD/luavol.img" --vol-out "$BUILD/sysvol.img" \
      --gzip "$BUILD/gzip" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★★ v0.11.0：MicroPython（/bin/mp 驱动 + /lib/micropython.bin 解释器，逐字节回读自检）
#   为什么接在 sysvol.img 之后：lua/tcc/gzip 已经在那块卷里，MicroPython 只是再"加两个文件"，
#   与 tcc/lua/gzip 的链式写法完全一致。内核命令 `micropython`/`python`/`mp` 只认
#   proc64_start_elf64("/bin/mp")，不关心它是第几步装进卷的。
#   ★ 原地更新（--vol-in == --vol-out）是安全的：packer 先把整卷读进内存、自检通过后才落盘。
#     这样下游 edit_pack_win.py 仍然读 sysvol.img，一个字都不用改。
"$PY" tools/micropython_pack_win.py --vol-in "$BUILD/sysvol.img" --vol-out "$BUILD/sysvol.img" \
      --drv "$BUILD/mp" --bin "$BUILD/micropython.bin" \
      --script-dir user/micropython/demo      # ★ v0.11.6：/mpy/*.py（`mp /mpy/calc.py` 等）
# ★ A4-5：**第四步**——把 Ring 3 编辑器装进同一块卷（/bin/edit + 验收夹具 + 1 MiB 大文件），
#   并用编辑后的卷重拼演示盘（sysdisk.img 覆盖为含 /bin/edit 的那份；这一步之前的产物一个字节不动）。
bash user/apps/edit/build_edit.sh "$BUILD"
"$PY" tools/edit_pack_win.py --vol-in "$BUILD/sysvol.img" --vol-out "$BUILD/editvol.img" \
      --edit "$BUILD/edit" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ 本批（资源外置）：**第五步**——把内核里搬出来的 5 份 raw 资源写进同一块卷的 /etc：
#   /etc/logo.bin(144,000) / /etc/icon_mypc.bin(65,536) / /etc/icon_recycle.bin(65,536) /
#   /etc/icon_term.bin(65,536) / /etc/icon_start.bin(16,384) —— 合计 356,992 B（= 内核省下的字节）。
#   为什么放在最后一步：前四步的产物（shell/tcc/lua/gzip/edit）一个字节都不动，本步只"再加 5 个文件"。
#   盘内位置：全部落在**已存在**的 /etc 里（不新建根级目录 —— 理由见 kernel/icons64.h 的 ★ 段）。
#   ★ 二级间接：/etc/logo.bin 是 282 块 > 132 块，走 VimtuFS2 v4 的 dind（tcc_pack_win.py 已实现），
#   脚本用 tcc_pack_win.verify 把 5 个文件逐字节回读比对（直接块 / ind / dind 三级）。
"$PY" tools/assets_pack_win.py --vol-in "$BUILD/editvol.img" --vol-out "$BUILD/assetsvol.img" \
      --res build --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"

# ★ B5（本批）：**GNU make 与 tar**（交付 = 系统卷里的文件，内核里一个字节都不加）。
#   为什么这样交付（内核区只剩 ~700 KB）：make 是 300 KB 量级的构建工具，装不进 64 KiB 的
#   主程序装载窗口 —— 与 /bin/tcc、/bin/lua 同构：一个 < 64 KiB 的驱动 /bin/make
#   （user/make/makedrv.c）mmap 到 4GiB+0x90000、把 /lib/make.bin 的段搬进去再 jmp。
#   tar 只有 53 KB，直接当主程序装（不引驱动）。
#   容器里同时补一份 **/bin/sh**（= shell.bin 的字节）：GNU make 的 recipe 就是 `/bin/sh -c '<recipe>'`，
#   而本批刚给 ring3 shell 加了 `-c` 与 make 需要的语义子集（见 user/shell/main.c 的 B5 段）。
echo "==> ★ B5：GNU make（/bin/make + /lib/make.bin + /bin/sh）与 tar（/bin/tar）→ 系统卷"
bash tools/make_build_win.sh "$BUILD"
bash tools/tar_build_win.sh "$BUILD"
"$PY" tools/make_pack_win.py --vol-in "$BUILD/assetsvol.img" --vol-out "$BUILD/makevol.img" \
      --make "$BUILD/make" --bin "$BUILD/make.bin" --shell "$BUILD/shell.bin" \
      --demo-dir user/make/demo --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
"$PY" tools/tar_pack_win.py --vol-in "$BUILD/makevol.img" --vol-out "$BUILD/tarvol.img" \
      --tar "$BUILD/tar" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ 本批（用户态设备映射）：卷链的**最后一步** —— 把 /bin/drvdemo 写进同一块系统卷。
#   读 tarvol.img（上一步的产物）-> 写 drvsvcvol.img + 重拼 sysdisk.img。
#   ★ 与另一条线（Ring 3 合成器）的合流说明：他们的 /bin/wm.elf 由 tools/wm_pack_win.py 写；
#     两个"最后一步"必须**串成一条链**（谁的步骤在后面，谁就读前一步的 --vol-in），
#     否则后跑的那一步会用自己的卷覆盖 sysdisk.img、把前一步的文件丢掉。
#     合并时的正确接法：把本步的 --vol-in 改成上一步的输出卷（或把本步整体后移）。
# ★ 注意执行顺序：drvdemo.elf 要到后面（本文件"Ring 3 驱动服务骨架"那一段）才编出来，
#   所以装卷这一步**放在那里**（见下面的 drvdemo_pack_win.py 调用），不能放在这里。
# 同一条体积纪律：**内核二进制里不能出现 make/tar 的字节**（工具只从系统卷装载）。
# 探针 = tools/probe64.py（共享探针选择器；见该文件头部注释的 ⓪①②③④ 判据）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" \
      "$BUILD/make.bin" "$BUILD/make" "$BUILD/tar" "$BUILD/shell.bin"
# 断言（三条，都是"资源真的搬走了"的硬证据，判据见 tools/probe64.py 头部注释）：
#   ⓪ **整份文件**的字节在内核里搜不到（最硬的一条：objcopy 一塞回去就必红）；
#   ① 探针窗口不在内核里；④ 任一 1056 B 连续块也不在内核里（纯色/透明区域的块不算：
#      判据要求块内不同字节值 >= 8 —— 实测 logo_rgba.bin 的中段就是一片透明）。
#   ★ 为什么不再自己挑"最高熵 64B 窗口"：那个窗口可能是**两份二进制共享的公共数据表**
#     （CRC-32 表等，实测 gzip@21856 就是），共享探针选择器会跳过落在合法链接对象里的窗口。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" \
      build/logo_rgba.bin build/icon_mycomputer.bin \
      build/icon_recyclebin.bin build/icon_terminal.bin
# 同样的纪律单独钉一遍 icon_start.bin（它的"内置兜底"只剩 24x24 mip = 2,304 B，
#   64x64 原图必须只在卷里；否则这条搬移就是假的）。
"$PY" - "$BUILD/kernel64_os.bin" build/icon_start.bin build/icon_start_mini.bin <<'PYASSET2'
import sys
k = open(sys.argv[1], "rb").read()
full = open(sys.argv[2], "rb").read()
mini = open(sys.argv[3], "rb").read()
mid = len(full) // 2
bad = 0
# ① 整份原图不能在内核里（64x64 RGBA = 16,384 B）
if full in k:
    sys.stderr.write("ERROR: 系统内核里含整份 icon_start.bin(64x64, %d B)\n" % len(full))
    bad = 1
# ② 中段 64B 探针（仅当它不是"内核里到处都是的同色窗口"时才有判别力）
probe = full[mid:mid + 64]
if len(set(probe)) >= 8 and probe in k:
    sys.stderr.write("ERROR: 系统内核里仍有 icon_start.bin(64x64) 的 64B 探针（偏移 %d）\n" % mid)
    bad = 1
# ③ 内置的 24x24 mip 必须在（无卷盘的兜底就靠它）
if mini not in k:
    sys.stderr.write("ERROR: 系统内核里找不到 icon_start_mini.bin（%d B）\n" % len(mini))
    bad = 1
if not bad:
    print("    断言 OK：icon_start.bin 原图（%d B）不在内核里；内核里只有 24x24 mip（%d B）"
          % (len(full), len(mini)))
raise SystemExit(bad)
PYASSET2
# 断言：内核二进制里**不能**出现 shell.bin 的字节（交付方式必须是"系统卷里的文件"）。
# 探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先，见该文件头部注释）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/shell.bin"

# ★ A4-2b 的同一条纪律：**内核二进制里不能出现 tcc 的字节**（tcc 只从系统卷 /lib/tcc.bin 装载）。
# 探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/tcc.bin"

# ★ A4-4 的同一条纪律：**内核二进制里不能出现 Lua 与 gzip 的字节**（两者都只从系统卷装载；
#   内核区只剩 ~187 KB，交付一律"卷里的文件"）。探针 = tools/probe64.py（共享探针选择器）：
#   它会跳过"两份二进制共享的公共数据表"造成的假命中 —— 实测 gzip@21856 的 64 B 是标准 CRC-32 表
#   的一段，而内核链接进来的 build64/os/vfs64.o 里有一模一样的 1037 B（旧门禁就在这里假红）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" "$BUILD/lua.bin" "$BUILD/gzip"

# ★ A4-5 的同一条纪律：**内核二进制里不能出现编辑器 /bin/edit 的字节**（它只从系统卷装载）。
#   探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/edit"

# ★ A5 的同一条纪律：**内核二进制里不能出现 /wlclient.elf 的字节**（它只从系统卷装载）。
#   探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先 → 不满足判据时退到通用候选）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/wlclient.elf"

echo "==> ★ A4-2a：ring3 系统调用探针（chdir/rename/rmdir/dup2/utime + execve 失败路径的真证据）"
# 为什么源码由构建脚本生成：本批只允许改 kernel/*、build64.sh、tests/a42a64_test.py、docs —— user/
#   由另一条线在改。这份**验收用**的 ring3 程序因此不落在 user/ 里：源码在构建目录里生成、编成
#   build64/a42a_sys.elf，然后由 tests/a42a64_test.py 装进测试夹具盘的卷里（/bin/a42a_sys.elf），
#   终端里用 `elfrun /bin/a42a_sys.elf` 跑（真进程 + 真系统调用）。
#   它用的是 **syscall 指令 + Linux 号段**（与 musl/shell 同一条 ABI），不是 int 0x80 自有号段。
cat > "$BUILD/a42a_sys.c" <<'A42A_CEOF'
/* a42a_sys.c - A4-2a ring3 系统调用探针（构建期生成；自包含：不 include 任何头、不依赖 libc） */
typedef long i64;
typedef unsigned long u64;

static i64 sc3(i64 n, i64 a, i64 b, i64 c) {
    i64 r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}
static i64 sc0(i64 n) { return sc3(n, 0, 0, 0); }
static i64 sc1(i64 n, i64 a) { return sc3(n, a, 0, 0); }
static i64 sc2(i64 n, i64 a, i64 b) { return sc3(n, a, b, 0); }

static void out_str(const char* s) {
    int n = 0;
    while (s[n]) n++;
    (void)sc3(1, 1, (i64)(u64)s, n);          /* write(1, ...) -> 内核控制台（串口 + 屏幕） */
}
static void out_num(i64 v) {
    char b[24];
    int n = 0;
    u64 x;
    if (v < 0) { b[n++] = '-'; x = (u64)(-v); } else { x = (u64)v; }
    char t[24];
    int k = 0;
    if (x == 0) t[k++] = '0';
    while (x) { t[k++] = (char)('0' + (int)(x % 10u)); x /= 10u; }
    while (k) b[n++] = t[--k];
    b[n] = 0;
    out_str(b);
}
static void ev(const char* tag, i64 v) { out_str("A42A "); out_str(tag); out_str("="); out_num(v); out_str("\n"); }

static char  g_cwd[64];
static long  g_tm[2] = { 1, 2 };              /* utimbuf：显式时间（本内核如实 -ENOSYS） */
static long  g_status;

__attribute__((section(".text.start"), noreturn)) void _start(void) {
    /* ① execve 失败路径：/nope.bin 不存在 -> 预检失败 -> -ENOENT，**本进程继续跑**（不再 #PF/PANIC） */
    const i64 ex = sc3(59, (i64)(u64)"/nope.bin", 0, 0);

    /* ② 打开重定向目标 + dup2(file -> 1)：把 stdout 换成文件（重定向的落地动作） */
    const i64 fo = sc3(2, (i64)(u64)"/tmp/a42a_out.txt", 0x241 /*O_WRONLY|O_CREAT|O_TRUNC*/, 0644);
    const i64 d2 = sc2(33, fo, 1);

    /* ③ fork：子进程继承 fd 1 = 文件（"把某个 fd 作为 1 交给子进程"的真路径） */
    const i64 pid = sc0(57);
    if (pid == 0) {
        static const char cs[] = "A42A-child-stdout-in-file\n";
        static const char ce[] = "A42A child stderr on console (fd2 unbound)\n";
        (void)sc3(1, 1, (i64)(u64)cs, (i64)(sizeof(cs) - 1u));   /* -> 文件（fd 1 已被 dup2） */
        (void)sc3(1, 2, (i64)(u64)ce, (i64)(sizeof(ce) - 1u));   /* -> 控制台（fd 2 空槽 = 老语义） */
        (void)sc1(60, 0);
        for (;;) {}
    }
    const i64 w4 = sc3(61, pid, (i64)(u64)&g_status, 0);         /* wait4(pid, &status, 0) */

    /* ④ 用最小控制台 tty 对象把 stdout 换回来：open("/dev/console") + dup2 -> 之后输出回串口/屏幕 */
    const i64 tty = sc3(2, (i64)(u64)"/dev/console", 2 /*O_RDWR*/, 0);
    const i64 d2t = sc2(33, tty, 1);

    ev("execve_nope", ex);
    ev("dup2_file_to_1", d2);
    ev("fork_pid", pid);
    ev("wait4", w4);
    ev("wait_status", g_status);
    ev("tty_fd", tty);
    ev("dup2_tty_to_1", d2t);
    ev("ioctl_tiocgwinsz_on_tty1", sc3(16, 1, 0x5413 /*TIOCGWINSZ*/, (i64)(u64)g_cwd));
    ev("ioctl_tcgets_on_tty1", sc3(16, 1, 0x5401 /*TCGETS*/, (i64)(u64)g_cwd));

    /* ⑤ chdir / getcwd（含相对路径 ".."：/tmp -> /） */
    ev("chdir_tmp", sc1(80, (i64)(u64)"/tmp"));
    (void)sc2(79, (i64)(u64)g_cwd, (i64)sizeof(g_cwd));
    out_str("A42A getcwd_in_tmp="); out_str(g_cwd); out_str("\n");
    ev("chdir_missing", sc1(80, (i64)(u64)"/a42a_nope"));
    ev("chdir_file", sc1(80, (i64)(u64)"/bin/shell.bin"));
    ev("chdir_rel_dotdot", sc1(80, (i64)(u64)".."));
    (void)sc2(79, (i64)(u64)g_cwd, (i64)sizeof(g_cwd));
    out_str("A42A getcwd_root="); out_str(g_cwd); out_str("\n");
    ev("getcwd_small_buf", sc2(79, (i64)(u64)g_cwd, 1));   /* 缓冲 1 字节 = 装不下 "/" + NUL -> ERANGE */

    /* ⑥ 相对路径的 open/stat（按 cwd 解析）：回到 /tmp 再建文件 */
    (void)sc1(80, (i64)(u64)"/tmp");
    ev("open_rel", sc3(2, (i64)(u64)"a42a_rel.txt", 0x241, 0644));
    ev("stat_rel", sc2(4, (i64)(u64)"a42a_rel.txt", (i64)(u64)g_cwd));

    /* ⑦ rename：同目录成功 / 源缺失 / 目标已存在 / 跨目录（如实 -ENOSYS） */
    (void)sc2(82, (i64)(u64)"a42a_rel.txt", (i64)(u64)"a42a_rel2.txt");
    ev("rename_rel_ok", sc2(82, (i64)(u64)"a42a_rel2.txt", (i64)(u64)"a42a_abs.txt"));
    ev("rename_missing", sc2(82, (i64)(u64)"/tmp/a42a_no.txt", (i64)(u64)"/tmp/a42a_x.txt"));
    ev("rename_exists", sc2(82, (i64)(u64)"/tmp/a42a_abs.txt", (i64)(u64)"/tmp/a42a_out.txt"));
    ev("rename_cross_dir", sc2(82, (i64)(u64)"/tmp/a42a_abs.txt", (i64)(u64)"/a42a_moved.txt"));

    /* ⑧ rmdir：成功 / 缺失 / 非空 / 目标是文件 / 根目录 */
    ev("mkdir_d", sc1(83, (i64)(u64)"/tmp/a42a_d"));
    ev("rmdir_ok", sc1(84, (i64)(u64)"/tmp/a42a_d"));
    ev("rmdir_missing", sc1(84, (i64)(u64)"/tmp/a42a_nodir"));
    ev("rmdir_root", sc1(84, (i64)(u64)"/"));
    ev("mkdir_ne", sc1(83, (i64)(u64)"/tmp/a42a_ne"));
    ev("mkdir_ne_sub", sc1(83, (i64)(u64)"/tmp/a42a_ne/sub"));
    ev("rmdir_nonempty", sc1(84, (i64)(u64)"/tmp/a42a_ne"));
    ev("rmdir_ne_sub", sc1(84, (i64)(u64)"/tmp/a42a_ne/sub"));
    ev("rmdir_ne_again", sc1(84, (i64)(u64)"/tmp/a42a_ne"));
    ev("rmdir_file", sc1(84, (i64)(u64)"/tmp/a42a_abs.txt"));

    /* ⑨ utime：NULL = 幂等成功；缺路径 = -ENOENT；显式时间 = -ENOSYS（如实） */
    ev("utime_null", sc2(132, (i64)(u64)"/tmp/a42a_abs.txt", 0));
    ev("utime_missing", sc2(132, (i64)(u64)"/tmp/a42a_nofile.txt", 0));
    ev("utime_explicit", sc2(132, (i64)(u64)"/tmp/a42a_abs.txt", (i64)(u64)g_tm));

    /* ⑩ dup2 / close 的失败路径（错误码必须准确） */
    ev("dup2_bad_old", sc2(33, 99, 1));
    ev("dup2_bad_new", sc2(33, tty, 40));
    ev("dup2_same", sc2(33, 1, 1));
    ev("close_stdin_unbound", sc1(3, 0));
    ev("close_tty1", sc1(3, 1));
    ev("write1_after_close", sc3(1, 1, (i64)(u64)"A42A back on console after close(1)\n", 34));
    out_str("A42A done=0\n");
    (void)sc1(60, 0);
    for (;;) {}
}
A42A_CEOF
clang --target=x86_64-unknown-none-elf -nostdinc -ffreestanding -nostdlib -fno-builtin \
  -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone \
  -mno-sse -mno-sse2 -mno-mmx -mno-avx -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -ffunction-sections -fdata-sections -std=c11 -O2 -Wall -Wextra \
  -c "$BUILD/a42a_sys.c" -o "$BUILD/a42a_sys.o"
$LD -m elf_x86_64 -T user/lib/user64.ld --gc-sections -o "$BUILD/a42a_sys.elf" "$BUILD/a42a_sys.o"
A42A_SZ=$(stat -c%s "$BUILD/a42a_sys.elf")
if [ "$A42A_SZ" -gt 65536 ]; then
    echo "ERROR: a42a_sys.elf $A42A_SZ B 超过 64KiB（用户窗口装载区上限）" >&2
    exit 1
fi
echo "    $BUILD/a42a_sys.elf = $A42A_SZ B（syscall 指令 + Linux 号段；由 tests/a42a64_test.py 装进夹具卷 /bin/a42a_sys.elf）"

echo "==> ★ 本批：Ring 3 驱动服务骨架 /bin/drvdemo（**不内嵌**内核，卷交付；pci_map_bar 的真实用户）"
# 交付方式与 /bin/shell.bin、/wlclient.elf 完全相同的一条纪律：**内核二进制里一个字节都不加**。
#   1) 源码 user/svc/drvdemo.c 自足（不 include 任何头、不链 user/lib）：另一条线在改 user/lib 与
#      user/shell，这份程序不依赖它们就不会被它们的中间态带崩；
#   2) 链接脚本复用 user/lib/user64.ld（4GiB 定址 + .text.start 第一 + .image_end 哨兵）——
#      与 A4-2a 的 ring3 探针同一套，kernel/elf64.cpp 的装载门槛逐条满足；
#   3) 产物只落 build64/drvdemo.elf，由 tools/drvdemo_pack_win.py 写进系统卷的 /bin/drvdemo
#      （验收夹具 tests/drvsvc64_test.py 也会自己写一份到它的夹具卷里）。
DRVDEMO_SZ=0
clang --target=x86_64-unknown-none-elf -nostdinc -ffreestanding -nostdlib -fno-builtin \
  -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone \
  -mno-sse -mno-sse2 -mno-mmx -mno-avx -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -ffunction-sections -fdata-sections -std=c11 -O2 -Wall -Wextra \
  -c user/svc/drvdemo.c -o "$BUILD/drvdemo.o"
$LD -m elf_x86_64 -T user/lib/user64.ld --gc-sections -o "$BUILD/drvdemo.elf" "$BUILD/drvdemo.o"
DRVDEMO_SZ=$(stat -c%s "$BUILD/drvdemo.elf")
if [ "$DRVDEMO_SZ" -gt 65536 ]; then
    echo "ERROR: drvdemo.elf $DRVDEMO_SZ B 超过 64KiB（用户窗口装载区上限）" >&2
    exit 1
fi
# 断言：内核二进制里**不能**出现 drvdemo 的字节（交付方式必须是"系统卷里的文件"）。
# 探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/drvdemo.elf"
echo "    /bin/drvdemo = $DRVDEMO_SZ B（静态 ELF64；由 tools/drvdemo_pack_win.py 装进系统卷）"
if [ -f "$BUILD/drvdemo.elf" ] && [ -f "$BUILD/tarvol.img" ]; then
    "$PY" tools/drvdemo_pack_win.py --vol-in "$BUILD/tarvol.img" --vol-out "$BUILD/drvsvcvol.img" \
          --drvdemo "$BUILD/drvdemo.elf" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
fi

# ★ 本批（演示程序搬进系统卷）：卷链的**最后一步** —— 把 18 份演示程序写进同一块系统卷
#   （/hello.elf、/musl_hello.elf、/sig64.elf、/evshm.elf、/lib/ldvimtu.so、/lib/libfoo.so、
#    /dynhello.elf、/xmmsse.elf、/proc64.elf、/pipe64.elf、/spin.elf、/filedemo.elf、/hello.vap、
#    /bin/demo64.bin、/bin/hello_c.bin、/bin/libctest_c.bin、/bin/fbdemo_c.bin、/bin/fbdemo64.bin），
#   并用这卷重拼演示盘 build64/sysdisk.img（前面 drvdemo 那一步的产物一个字节不动：
#   读 drvsvcvol.img -> 写 demovol.img）。
#   工具写完**逐字节回读自检**；内核二进制里搜不到这些字节（上面那条 64B 探针断言）。
echo "==> ★ 本批：演示程序写进系统卷（18 份；内核里 0 字节）+ 重拼 sysdisk.img"
if [ -f "$BUILD/drvsvcvol.img" ]; then
    "$PY" tools/demo_pack_win.py --build "$BUILD" --vol-in "$BUILD/drvsvcvol.img" \
          --vol-out "$BUILD/demovol.img" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $BUILD/drvsvcvol.img（卷链上一步没跑成）—— 演示程序没装进系统卷" >&2
    exit 1
fi

# ★ 本批：**busybox（静态 musl）+ 装载驱动 + applet 包装程序 + 用户态目录索引** -> 系统卷。
#   与前面几批同一条体积纪律：交付 = 系统卷里的文件，**内核镜像里一个字节都不加**；
#   下面用共享探针选择器（tools/probe64.py）把三份交付物在内核里各搜一遍（搜到就构建失败）。
#   卷链顺序：读上一步的 demovol.img（没有就退到 drvsvcvol.img / tarvol.img）-> busyboxvol.img，
#   并用这卷重拼 sysdisk.img。
echo "==> ★ 本批：busybox（Ring 3 日常工具集）构建 + 装进系统卷 + 重拼 sysdisk.img"
bash tools/busybox_build_win.sh "$BUILD"
BB_VOL_IN="$BUILD/demovol.img"
[ -f "$BB_VOL_IN" ] || BB_VOL_IN="$BUILD/drvsvcvol.img"
[ -f "$BB_VOL_IN" ] || BB_VOL_IN="$BUILD/tarvol.img"
"$PY" tools/busybox_pack_win.py --vol-in "$BB_VOL_IN" --vol-out "$BUILD/busyboxvol.img" \
      --busybox-bin "$BUILD/busybox.bin" --busybox-drv "$BUILD/busybox" --bbwrap "$BUILD/bbwrap" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# 与前面几批同一条体积纪律（判据见 tools/probe64.py 头部注释）：三份交付物都必须"内核里搜不到"。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" \
      "$BUILD/busybox.bin" "$BUILD/busybox" "$BUILD/bbwrap"

# ★ 本批（系统音效）：4 段**自合成** wav 素材 + 用户态播放器 /bin/sounder —— 不内嵌内核，卷交付。
#   1) tools/sounds_gen.py 合成 48k/16/2 的 4 段素材（纯标准库、无随机数/无时间戳 = 逐字节可复现；
#      全部自己合成 = 零第三方素材、零许可风险）；
#   2) user/apps/sounder.c 自足（不 include 任何头、不链 user/lib —— 另一条线在改 user/lib 与
#      user/shell，不依赖它们就不会被它们的中间态带崩），链接脚本复用 user/lib/user64.ld；
#   3) 两者都只落 build64/，由 tools/sounder_pack_win.py 写进系统卷（/bin/sounder +
#      /usr/share/sounds/*.wav，写完**逐字节回读自检**）：读上一步 busyboxvol.img -> soundvol.img，
#      并用这卷重拼 sysdisk.img。
#   同一条体积纪律：素材与播放器在内核二进制里必须搜不到（共享探针选择器 tools/probe64.py）。
echo "==> ★ 本批：系统音效（4 段自合成素材 + /bin/sounder；内核里 0 字节）"
"$PY" tools/sounds_gen.py --out-dir "$BUILD/sounds"
SOUNDER_SZ=0
clang --target=x86_64-unknown-none-elf -nostdinc -ffreestanding -nostdlib -fno-builtin \
  -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone \
  -mno-sse -mno-sse2 -mno-mmx -mno-avx -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -ffunction-sections -fdata-sections -std=c11 -O2 -Wall -Wextra \
  -c user/apps/sounder.c -o "$BUILD/sounder.o"
$LD -m elf_x86_64 -T user/lib/user64.ld --gc-sections -o "$BUILD/sounder.elf" "$BUILD/sounder.o"
SOUNDER_SZ=$(stat -c%s "$BUILD/sounder.elf")
if [ "$SOUNDER_SZ" -gt 65536 ]; then
    echo "ERROR: sounder.elf $SOUNDER_SZ B 超过 64KiB（用户窗口装载区上限）" >&2
    exit 1
fi
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" "$BUILD/sounder.elf" \
      "$BUILD/sounds/startup.wav" "$BUILD/sounds/notify.wav" \
      "$BUILD/sounds/click.wav" "$BUILD/sounds/error.wav"
echo "    /bin/sounder = $SOUNDER_SZ B（静态 ELF64；由 tools/sounder_pack_win.py 装进系统卷）"
SND_VOL_IN="$BUILD/busyboxvol.img"
[ -f "$SND_VOL_IN" ] || SND_VOL_IN="$BUILD/demovol.img"
[ -f "$SND_VOL_IN" ] || SND_VOL_IN="$BUILD/tarvol.img"
if [ -f "$SND_VOL_IN" ] && [ -f "$BUILD/sounder.elf" ]; then
    "$PY" tools/sounder_pack_win.py --vol-in "$SND_VOL_IN" --vol-out "$BUILD/soundvol.img" \
          --sounder "$BUILD/sounder.elf" --sounds-dir "$BUILD/sounds" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $SND_VOL_IN（卷链上一步没跑成）—— 音效没装进系统卷" >&2
    exit 1
fi


# ★ 本批（Ring 3 文字栈）：卷链的**最后一步** —— 把 /bin/fontdemo.elf + 四份字库 + /lib/wm.elf
#   写进同一块系统卷（读上一步 soundvol.img -> 写 fontvol.img），并用这卷重拼 sysdisk.img。
#   字库来源 = 构建期子集 build/font_*.ttf（与内核用的是同一批，见 tools/fontdemo_pack_win.py 头部
#   说明：全量 Fonts-open/*.ttf 是 10.6 MB，卷只有 12.67 MB、用户态 mmap 区只有 15.4 MiB）。
#   ★ 合成器装成 /lib/wm.elf（**不是** /bin/wm.elf）：内核 wl64_wm64("/bin/wm.elf") 是在
#     gui64_run 之前同步等待的（kernel/kernel64.cpp:1173），那时桌面/终端还没起来；卷里不放
#     /bin/wm.elf，wm 由 /bin/fontdemo 在桌面期自己 fork+execve（见 user/apps/fontdemo.c 顶部）。
echo "==> ★ Ring 3 文字栈：/bin/fontdemo + 四份字库 + /lib/wm.elf 装进系统卷"
FONT_VOL_IN="$BUILD/soundvol.img"
[ -f "$FONT_VOL_IN" ] || FONT_VOL_IN="$BUILD/busyboxvol.img"
if [ -f "$FONT_VOL_IN" ] && [ -f "$BUILD/fontdemo.elf" ]; then
    "$PY" tools/fontdemo_pack_win.py --vol-in "$FONT_VOL_IN" --vol-out "$BUILD/fontvol.img" \
          --fontdemo "$BUILD/fontdemo.elf" --wm "$BUILD/wm.elf" --calc "$BUILD/calc.elf" \
          --mines "$BUILD/mines.elf" --notepad "$BUILD/notepad.elf" --taskmgr "$BUILD/taskmgr.elf" \
          --monitor "$BUILD/monitor.elf" --about "$BUILD/about.elf" --recycle "$BUILD/recycle.elf" --fonts-dir "$RES" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $FONT_VOL_IN 或 $BUILD/fontdemo.elf —— 文字栈没装进系统卷" >&2
    exit 1
fi

# ★ P9：**用户态网络栈**（/bin/netd）—— 内核侧只有 net_raw(53) 那条"原始帧收发"，DHCP/DNS/UDP/TCP
#   全部在这里（user/net/netd.c，自足：不 include 任何头、不链 user/lib，与 /bin/sounder 同一条纪律）。
#   为什么 -Os 而不是 -O2：内核 elf64 装载器把**主程序装载区**硬限在用户窗口低 64 KiB
#   （kernel/elf64.cpp 的 e64_lo64/e64_hi64），-O2 对 1600 行代码会大量展开/向量化，实测
#   netd.elf 111,760 B（越界），-Os 实测 39,768 B（PT_LOAD memsz 合计 32,361 B）—— 一个字节不越界。
#   交付纪律同上：只落 build64/，由 tools/net_pack_win.py 写进系统卷（/bin/netd，写完逐字节回读自检），
#   并用 probe64.py 确认内核二进制里搜不到它。
echo "==> ★ P9：用户态网络栈 /bin/netd（int 0x80 号 53 net_raw 之上：ARP/IPv4/ICMP/UDP/DHCP/DNS/TCP）"
NETD_SZ=0
clang --target=x86_64-unknown-none-elf -nostdinc -ffreestanding -nostdlib -fno-builtin \
  -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone \
  -mno-sse -mno-sse2 -mno-mmx -mno-avx -fno-asynchronous-unwind-tables -fno-unwind-tables \
  -ffunction-sections -fdata-sections -std=c11 -Os -Wall -Wextra \
  -c user/net/netd.c -o "$BUILD/netd.o"
$LD -m elf_x86_64 -T user/lib/user64.ld --gc-sections -o "$BUILD/netd.elf" "$BUILD/netd.o"
NETD_SZ=$(stat -c%s "$BUILD/netd.elf")
# 主程序装载区硬上限（kernel/elf64.cpp）：PT_LOAD 必须落在 4GiB..4GiB+64KiB
"$PY" - "$BUILD/netd.elf" <<'PYEOF'
import struct, sys
d = open(sys.argv[1], "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "/bin/netd 不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "/bin/netd 不是 ET_EXEC/x86_64"
phoff = struct.unpack_from("<Q", d, 32)[0]
phes, phn = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
lo, hi, segs = 0x100000000, 0x100000000 + 0x10000, []
for i in range(phn):
    o = phoff + i * phes
    t = struct.unpack_from("<I", d, o)[0]
    va = struct.unpack_from("<Q", d, o + 16)[0]
    msz = struct.unpack_from("<Q", d, o + 40)[0]
    assert t not in (2, 3), "/bin/netd 出现 PT_DYNAMIC/PT_INTERP"
    if t == 1:
        assert lo <= va and va + msz <= hi, \
            "PT_LOAD 越出主程序装载区（va=%#x msz=%#x）" % (va, msz)
        segs.append((va, msz))
ent = struct.unpack_from("<Q", d, 24)[0]
assert any(va <= ent < va + m for va, m in segs), "入口不在任何 PT_LOAD 内"
assert len(d) <= 96 * 1024, "/bin/netd 超过内核读盘缓冲 96 KiB"
print("    /bin/netd ELF 检查 OK：%d 个 PT_LOAD，memsz 合计 %d B（装载区 <= 65536 B）"
      % (len(segs), sum(m for _, m in segs)))
PYEOF
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" "$BUILD/netd.elf"
echo "    /bin/netd = $NETD_SZ B（静态 ELF64；由 tools/net_pack_win.py 装进系统卷）"
NET_VOL_IN="$BUILD/fontvol.img"
[ -f "$NET_VOL_IN" ] || NET_VOL_IN="$BUILD/soundvol.img"
if [ -f "$NET_VOL_IN" ] && [ -f "$BUILD/netd.elf" ]; then
    "$PY" tools/net_pack_win.py --vol-in "$NET_VOL_IN" --vol-out "$BUILD/netvol.img" \
          --netd "$BUILD/netd.elf" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $NET_VOL_IN 或 $BUILD/netd.elf —— 网络栈没装进系统卷" >&2
    exit 1
fi

# ============================================================================
# ★ 本批（用户计划 ⑩）：**应用商店 + 包管理器** —— 全部用户态，内核 0 字节
#   1) user/store/build_store.sh 编四个 ring3 程序（/bin/vpkg、/bin/store + 两个示例包载荷），
#      并在脚本里复算"PT_LOAD 落在 4GiB..4GiB+64KiB"这条硬约束（与 kernel/elf64.cpp 同判据）；
#   2) tools/store_pack_win.py --make-shipped 造**套件仓库**（两个 .vap64 用 SDK 的 vap64_pack、
#      三个 .deb 是真 ar + control.tar.gz/data.tar.gz，含反例）+ index.json；
#   3) 同一步把 /bin/vpkg、/bin/store、/opt/vpkg/index.json、/opt/vpkg/repo/* 写进系统卷
#      （VimtuFS2 v4）并**逐字节回读自检**，拼出新的 build64/sysdisk.img；
#   4) probe64.py 断言内核二进制里搜不到这四个程序的字节（交付 = 卷里的文件）。
#   端到端验收：python tests/vpkg64_test.py（CLI / deb / GUI 三路 + 反例 + 宿主侧卷校验）。
# ============================================================================
echo "==> ★ 包管理器：/bin/vpkg + /opt/vpkg 仓库（全用户态，内核 0 字节）"
# ★ v0.12.13（用户要求"删除旧的应用商店"）：/bin/store（GUI 商店）**整套下线** ——
#   ① user/store/build_store.sh 不再编译 store.c；
#   ② 这里不再把 store.elf 传给打包器，所以系统卷里没有 /bin/store；
#   ③ kernel/app64.cpp 的内置应用表与种子快捷方式里的"商店"一并删除。
#   包的安装能力保留：/bin/vpkg（以及由同一份字节派生的 /usr/bin/dpkg、/usr/bin/apt）。
bash user/store/build_store.sh
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid \
      "$BUILD/store/vpkg.elf" "$BUILD/store/demo_cli.elf" "$BUILD/store/demo_gui.elf"
"$PY" tools/store_pack_win.py --make-shipped --repo-out "$BUILD/store/repo" \
      --vpkg "$BUILD/store/vpkg.elf"
STORE_VOL_IN="$BUILD/netvol.img"
[ -f "$STORE_VOL_IN" ] || STORE_VOL_IN="$BUILD/fontvol.img"
if [ -f "$STORE_VOL_IN" ] && [ -f "$BUILD/store/vpkg.elf" ]; then
    "$PY" tools/store_pack_win.py --vol-in "$STORE_VOL_IN" --vol-out "$BUILD/storevol.img" \
          --vpkg "$BUILD/store/vpkg.elf" \
          --repo "$BUILD/store/repo" --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $STORE_VOL_IN 或 build64/store/vpkg.elf —— 包管理器没装进系统卷" >&2
    exit 1
fi

echo "==> ★ v0.5.8：系统预设头像 / 预设壁纸写进卷（/Avatars + /Wallpapers，两个独立目录）"
# 为什么放在**链尾**：卷链上第一个 pack 步骤是从"原始区"重建卷的，make_shellvol 里加的
# /Wallpapers、/Avatars 传不下来（实测：shellvol.img 有、所有后续 *vol.img 都没有）。
# 所以预设必须在最后一步单独追加一次；这一步的产物直接就是 sysdisk.img。
"$PY" tools/presets_pack_win.py --vol-in "$BUILD/storevol.img" \
      --vol-out "$BUILD/presetsvol.img" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ v0.6.1：图标**逐张 PNG** 写进系统卷的 /System/icons/（原因：v0.6.0 把 inode 上限放到 2048，
#   才能把 110 张图标从 "iconpack.bin 一个打包 blob" 拆成能看见的文件；
#   内核 icons64 第一优先级就是 /icons/<sub>/<name>@<size>.png，命中打 src=vfs，
#   没命中才回退 iconpack.bin。这一步的产物直接就是 sysdisk.img。
echo "==> ★ v0.6.1：图标拆成逐张 PNG 装进 /System/icons（内核里 0 字节）"
#  ★ 必须接上游卷（--vol-in）：不接就从空白卷开始，把链上已装的 400+ 个文件全丢（实测 used 407 -> 114）
"$PY" tools/icons_pack_win.py --icons "$BUILD/../build/icons" \
      --vol-in "$BUILD/presetsvol.img" --vol-out "$BUILD/iconsvol.img" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"

# ★ v0.7.5：用户态 dpkg/apt + 一个自包含测试 .deb 写进系统卷
echo "==> v0.9.42 (L1): dpkg/apt front-end = /bin/vpkg bytes (argv[0] decides) -> /usr/bin (+ test .deb)"
"$PY" tools/dpkg_pack_win.py \
      --vol-in "$BUILD/iconsvol.img" --vol-out "$BUILD/dpkgvol.img" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ v0.9.30：vmtool 装进 /usr/bin（ACL/配额/日志/快照 的用户态入口；上一步的 dpkgvol 当输入卷）
echo "==> ★ v0.9.30：vmtool（ring-3 ACL/配额/日志/快照 入口）装进 /usr/bin"
"$PY" tools/vmtool_pack_win.py \
      --vol-in "$BUILD/dpkgvol.img" --vol-out "$BUILD/vmtoolvol.img" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ v0.9.33：ring3 驱动框架三件套（ext4svc / drvwatch / etc/r3drv.conf）装进系统卷
#   为什么接在 vmtool 之后：打包链是"卷进卷出"，上一步的 vmtoolvol.img 就是本步的输入卷。
#   为什么 /etc/r3drv.conf 必须构建期落盘：验收要用**等长字节替换**切换 autostart/bench/crash，
#   文件不存在就无可替换（详见 tools/drivers_pack_win.py 头部）。
echo "==> ★ v0.9.33：ext4svc / drvwatch / /etc/r3drv.conf 装进系统卷"
"$PY" tools/drivers_pack_win.py \
      --dir "$BUILD" \
      --vol-in "$BUILD/vmtoolvol.img" --vol-out "$BUILD/drvvol.img" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ★ v0.9.43（W0）：/bin/peinfo + 三份真 exe 语料装进系统卷。
#   为什么插在这里：卷链是"卷进卷出"，drivers_pack 是**最后一环**（它的 --disk 重拼了 sysdisk.img）；
#   本步用 drvvol.img 当输入、再重拼一次 sysdisk.img —— 于是**后面所有步骤（payload_embed 等）
#   什么都不用改**，自动就拿到带 peinfo 的卷。这是这条链上最不容易出错的插入点。
echo "==> v0.9.43 (W0): /bin/peinfo + real PE corpus -> system volume"
"$PY" tools/peinfo_pack_win.py \
      --vol-in "$BUILD/drvvol.img" --vol-out "$BUILD/peinfovol.img" \
      --peinfo "$BUILD/peinfo" --peload "$BUILD/peload" --corpus "$BUILD/pexcorpus" \
      --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
# ============================================================================
# ★ v0.10.5：图片查看器 /bin/viewer + 图册 /Pictures/*（全用户态，内核 0 字节）
#   1) tools/mk_pics_win.ps1 用 .NET System.Drawing 现场造 PNG/JPG/BMP 三份验收图
#      （JPEG 编码器没有标准库可用；不想为此引第三方依赖）；
#   2) user/viewer/build_viewer.sh 编 /bin/viewer（vendored stb_image + wl_surface 窗口壳），
#      脚本内自检"静态 ELF64 / 无 PT_INTERP / PT_LOAD 落在大映像窗口 / 没有一页同时 W 与 X"；
#   3) tools/viewer_pack_win.py 把两样都写进系统卷并**逐字节回读**，再重拼 sysdisk.img；
#   4) probe64 断言内核二进制里搜不到 /bin/viewer 的字节（交付 = 卷里的文件）。
#   端到端验收：python tests/viewer64_test.py
# ============================================================================
echo "==> ★ v0.10.5：图片查看器 /bin/viewer + 图册 /Pictures（全用户态，内核 0 字节）"
powershell -NoProfile -ExecutionPolicy Bypass -File tools/mk_pics_win.ps1
bash user/viewer/build_viewer.sh
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/viewer.elf"
echo "==> 图片查看器装卷"
if [ -f "$BUILD/peinfovol.img" ] && [ -f "$BUILD/viewer.elf" ]; then
    "$PY" tools/viewer_pack_win.py \
          --vol-in "$BUILD/peinfovol.img" --vol-out "$BUILD/viewervol.img" \
          --viewer "$BUILD/viewer.elf" --pics "$BUILD/pics" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $BUILD/peinfovol.img 或 build64/viewer.elf —— 图片查看器没装进系统卷" >&2
    exit 1
fi
# ============================================================================
# ★ 第三十八批 P3：ring-3「我的电脑 / 资源管理器」/bin/explorer.elf（全用户态；内核 explorer64.cpp 共存保留）
#   1) user/apps/build_explorer.sh 编 /bin/explorer.elf（explorer.c = kernel/explorer64.cpp 逐字拷贝 +
#      explorer_rt.c ring-3 运行时 + explorer_main.c 入口 + wl/utk/用户态 C 运行时），脚本内自检
#      "静态 ELF64 / 无 PT_INTERP/PT_DYNAMIC / PT_LOAD 落在大映像窗口 / 没有一页同时 W 与 X"；
#   2) tools/explorer_pack_win.py 把产物写进系统卷并**逐字节回读**，再重拼 sysdisk.img（卷链：
#      viewervol.img -> explorervol.img；下一环 TLS_VOL_IN 改成它）；**无 64 KiB 门**（大映像 mode 1）；
#   3) probe64 断言内核二进制里搜不到 /bin/explorer.elf 的字节（交付 = 卷里的文件）。
#   端到端验收：python tests/explorer64_test.py（单变量反向对照 = kernel/app64.cpp:520 的 exec 列）
# ============================================================================
echo "==> ★ 第三十八批 P3：资源管理器 /bin/explorer.elf（ring-3，「我的电脑」）"
bash user/apps/build_explorer.sh
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/explorer.elf"
echo "==> 资源管理器装卷"
if [ -f "$BUILD/viewervol.img" ] && [ -f "$BUILD/explorer.elf" ]; then
    "$PY" tools/explorer_pack_win.py \
          --vol-in "$BUILD/viewervol.img" --vol-out "$BUILD/explorervol.img" \
          --explorer "$BUILD/explorer.elf" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "ERROR: 缺少 $BUILD/viewervol.img 或 build64/explorer.elf —— 资源管理器没装进系统卷" >&2
    exit 1
fi

# ★ v0.12.4：**ring3 HTTPS 探针**（/bin/httpsprobe = mbedTLS 3.6.2 + musl 静态 ELF64）
# 交付纪律与 /bin/netd、/bin/viewer 完全同一条：**内核里一个字节都不加**，产物只落 build64/，
#   由 tools/tls_pack_win.py 写进系统卷（写完逐字节回读自检），再用 probe64.py 确认内核里搜不到。
# 为什么构建里真的要编它（而不是"留个脚本让人手动跑"）：
#   ① 它是"HTTPS 能用"的唯一判据载体，装机盘上没有它，验收就只能靠手工；
#   ② mbedTLS 的编译选项与探针必须**同一份** user config（结构体布局随配置变），
#      分成两步手动跑迟早会漂。
# 上游源码不在仓里（.gitignore 排除 third_party/{mbedtls,musl,…}）：没有源码时**不静默跳过**，
#   大声打一条 WARN 让"这版没有 HTTPS 能力"在构建日志里一眼可见（验收脚本会把它当 FAIL）。
echo "==> ★ v0.12.4：HTTPS 探针（mbedTLS 静态库 + /bin/httpsprobe）"
TLS_PROBE_OK=0
if [ -f third_party/mbedtls/library/ssl_tls.c ] && [ -f third_party/musl/lib/libc.a ]; then
    bash tools/mbedtls_build_win.sh
    bash tools/httpsprobe_build_win.sh "$BUILD"
    if [ -f "$BUILD/httpsprobe.elf" ]; then
        TLS_PROBE_OK=1
        # 内核二进制里不许出现探针的字节（它只从系统卷装载）
        "$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" "$BUILD/httpsprobe.elf"
    fi
else
    echo "WARN: 缺 third_party/mbedtls 或 third_party/musl —— 本版**没有** /bin/httpsprobe"
    echo "      先跑：py -3 tools/fetch_port_sources.py"
fi

# CA 根证书包（/etc/ssl/certs/ca.pem）。抓不到就**不写**这个文件（探针会如实报 UNTRUSTED），
#   但构建不因此失败 —— 离线构建是允许的，只是 HTTPS 判据拿不到。
echo "==> ★ v0.12.4：CA 根证书包（/etc/ssl/certs/ca.pem）"
CA_OPT=""
if "$PY" tools/fetch_ca_bundle.py --out "$BUILD/ca.pem"; then
    CA_OPT="--ca $BUILD/ca.pem"
else
    echo "WARN: 抓不到 CA 包（离线？）—— 系统卷里不会有 /etc/ssl/certs/ca.pem"
fi

echo "==> ★ v0.12.4：HTTPS 探针装卷"
TLS_VOL_IN="$BUILD/explorervol.img"
[ -f "$TLS_VOL_IN" ] || TLS_VOL_IN="$BUILD/viewervol.img"
[ -f "$TLS_VOL_IN" ] || TLS_VOL_IN="$BUILD/peinfovol.img"
if [ "$TLS_PROBE_OK" = "1" ] && [ -f "$TLS_VOL_IN" ]; then
    "$PY" tools/tls_pack_win.py --vol-in "$TLS_VOL_IN" --vol-out "$BUILD/tlsvol.img" \
          --probe "$BUILD/httpsprobe.elf" $CA_OPT \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "WARN: 跳过 HTTPS 探针装卷（缺 httpsprobe.elf 或上游卷 $TLS_VOL_IN）"
    # 卷链不能断：把上一步原样复制成 tlsvol.img，后面的步骤照旧能读
    if [ -f "$TLS_VOL_IN" ]; then cp "$TLS_VOL_IN" "$BUILD/tlsvol.img"; fi
fi
# ★ v0.10.9：下面的 payload_embed 读的是"盘大小 = 引导区 + 真实卷"的 sysdisk.img，
#   它把新的总扇区数写进 build64/sys_sectors.txt，于是 IMAGE_SECTORS（安装介质大小）
#   与 ISO 大小都自动跟着卷内容走，不需要在这里另加参数。
echo "==> ★ v0.5.11：把数据分区（VimtuFS2 卷）**并入安装载荷** system.img"
# ★ 真缺陷（旧批修）：system.img 原来只切了前 8073 扇区（MBR+引导+内核+64 扇区裸槽），
#   卷留在 sysdisk.img 的主分区起点 —— 于是用 ISO/安装介质**装到硬盘后目标盘该处是空字节**：
#     [VFS64] mount FAILED reason=magic -> mount_system FAILED
#     [CONF64] WARN NOT-PERSISTENT carrier=raw reason=no-vimtufs2-volume
#   结果装好的系统一切修改（图标位置/壁纸/主题/用户名/密码/新建文件夹）重启即丢。
#   修法：载荷 = 完整磁盘映像（主分区起点 + 卷扇区），安装器原样写盘 -> 目标盘自带卷。
# ★ v0.12.9：**浏览器装卷**（NetSurf 核心 + 自研 fetcher + Edge 风格前端 -> /bin/browser）
#   为什么放在这里：build64.sh 会清掉 build64/ 下的中间产物，所以 netsurf 三件套必须在本脚本里
#   重新跑；装卷必须接在 TLS 装卷（tlsvol.img）之后、payload_embed 之前 —— 卷链是一条。
echo "==> ★ v0.12.9：浏览器 /bin/browser（NetSurf 核心 + vimtu fetcher）"
BROWSER_OK=0
if [ -f third_party/netsurf/content/fetch.c ]; then
    # ★ v0.14.2（M0）：JS 绑定生成链 —— nsgenbind 宿主工具 → 223 个 .c（绑定）。
    #   必须排在 core 构建之前：netsurf_core_build_win.sh 的 javascript 组会去
    #   build64/netsurf/gen/duktape/*.c 里收源码，缺了它会直接报错停下（不给"编过但没接上 JS"）。
    bash tools/nsgenbind_build_win.sh    || echo "WARN: nsgenbind 构建失败（JS 绑定生成不出来）"
    bash tools/netsurf_gen_bindings.sh   || echo "WARN: JS 绑定生成失败（javascript 组会缺源）"
    bash tools/netsurf_lib_build_win.sh  || echo "WARN: netsurf 依赖库构建失败"
    bash tools/netsurf_core_build_win.sh || echo "WARN: netsurf 核心构建失败"
    bash tools/browser_build_win.sh      || echo "WARN: browser.elf 构建失败"
    [ -f "$BUILD/browser.elf" ] && BROWSER_OK=1
else
    echo "WARN: 缺 third_party/netsurf（先跑 py -3 tools/fetch_port_sources.py）—— 本次**没有** /bin/browser"
fi
BROWSER_VOL_IN="$BUILD/tlsvol.img"
[ -f "$BROWSER_VOL_IN" ] || BROWSER_VOL_IN="$BUILD/viewervol.img"
[ -f "$BROWSER_VOL_IN" ] || BROWSER_VOL_IN="$BUILD/peinfovol.img"
if [ "$BROWSER_OK" = "1" ] && [ -f "$BROWSER_VOL_IN" ]; then
    # 注意：**不带 --on**。发行卷里不能有 /etc/browser.on（那是夹具开关，带上会开机就拉起浏览器）。
    "$PY" tools/browser_pack_win.py --vol-in "$BROWSER_VOL_IN" --vol-out "$BUILD/browservol.img" \
          --browser "$BUILD/browser.elf" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img"
else
    echo "WARN: 浏览器装卷跳过（browser.elf 或输入卷缺失）—— 沿用 $BROWSER_VOL_IN"
    [ -f "$BROWSER_VOL_IN" ] && cp "$BROWSER_VOL_IN" "$BUILD/browservol.img"

fi
# ==================== ★ vpm：原生包管理器装卷（工程一）====================
# 位置：**浏览器装卷之后、payload_embed 之前** —— 卷链是"每个 packer 读上一块卷、写下一块"，
#   最后一个写的才算数；payload_embed_win.py 拿最终那块卷去拼 sysdisk.img。
# 装什么：/bin/vpm + /etc/vpm/sources.list + /opt/vpm/repo/{Packages,*.vpm}
#         + /var/lib/vpm/{lists,backup,cache}
# 一个字节都不进内核（与 /bin/vpkg / /bin/browser 同一条纪律）。
# 先编 /bin/vpm + 造仓库：**必须在这里做**，因为 build64.sh 开头 rm -rf 过 $BUILD，
# 上一轮留下的 build64/vpm/vpm.elf 与 build64/vpmrepo 都不在了。
if [ -f user/vpm/build_vpm.sh ]; then
    bash user/vpm/build_vpm.sh || echo "WARN: vpm 构建失败 —— 本次不会有 /bin/vpm" >&2
fi
if [ -f "$BUILD/vpm/vpm.elf" ]; then
    "$PY" tools/vpm_build.py --spec tools/vpm_shipped_spec.json --out "$BUILD/vpmrepo" \
        || echo "WARN: vpm_build.py 失败" >&2
    if [ -f "$BUILD/vpmrepo/Packages" ] || ls "$BUILD/vpmrepo"/*.vpm >/dev/null 2>&1; then
        "$PY" tools/vpm_repo.py --dir "$BUILD/vpmrepo" --type native --name local \
              --out "$BUILD/vpmrepo/Packages" || echo "WARN: vpm_repo.py 失败" >&2
    fi
fi
echo "==> ★ vpm：原生包管理器（依赖树 / 状态库 / 事务回滚 / 多源 / HTTP）"
if [ -f "$BUILD/vpm/vpm.elf" ] && [ -f "$BUILD/vpmrepo/Packages" ]; then
    VPM_VOL_IN="$BUILD/browservol.img"
    [ -f "$VPM_VOL_IN" ] || VPM_VOL_IN="$BUILD/storevol.img"
    "$PY" tools/vpm_pack_win.py --vol-in "$VPM_VOL_IN" --vol-out "$BUILD/vpmvol.img" \
          --vpm "$BUILD/vpm/vpm.elf" --repo "$BUILD/vpmrepo" || exit 1
    # 后续步骤继续用 browservol.img 这个名字（内容已经是 vpm 卷了）
    cp "$BUILD/vpmvol.img" "$BUILD/browservol.img"
else
    echo "WARN: 缺 build64/vpm/vpm.elf 或 build64/vpmrepo/Packages —— 本次没有 /bin/vpm" >&2
    echo "      先跑 bash user/vpm/build_vpm.sh，再 py -3 tools/vpm_build.py 造包 + vpm_repo.py 造索引" >&2
fi

# ★ v0.12.21：多线程验收程序 /bin/mtprobe（clone(CLONE_VM|CLONE_THREAD) + futex）
#   与 /bin/vpm、/bin/store 同一条纪律：**内核二进制里一个字节都不加**，只从夹具卷装载
#   （tests/mt64_test.py 用 tools/mt_pack_win.py 造盘时把 build64/mt/mtprobe.elf 落成
#   /bin/mtprobe + /etc/mt/task）。必须在链内重编：开头 rm -rf 过 $BUILD，
#   上一轮留下的 mtprobe.elf 不在了，夹具脚本会直接报"找不到 ELF"。
echo "==> ★ 多线程探针 /bin/mtprobe（真 clone 线程 + futex 等待队列的用户态验收体）"
if [ -f user/mt/build_mt.sh ]; then
    bash user/mt/build_mt.sh || echo "WARN: mtprobe 构建失败 —— 本次没有 build64/mt/mtprobe.elf" >&2
fi
# ★ v0.12.19：手搓统一应用商店 GUI（/bin/store）
#   六个模块 = user/store/st_draw.c / st_json.c / st_model.c / st_vpm.c / st_ui.c /
#   st_input.c / st_task.c + store_main.c（模块表见 user/store/st.h 头部）。
#   与 /bin/vpm、/bin/vpkg 同一条纪律：**内核二进制里一个字节都不加**，只从系统卷装载。
#   必须在构建链内重编 —— build64.sh 开头 rm -rf 过 $BUILD，上一轮的 store.elf 不在了。
#   ★ .exe 绝不经过商店：kernel/explorer64.cpp 的 EXP_RT_PE 分支直通 /bin/peload（本版明确保留）。
echo "==> ★ 应用商店 GUI：/bin/store（顶栏/侧栏/列表/状态栏 + 脏矩形局部重绘 + vpm runner）"
if [ -f user/store/build_store.sh ]; then
    bash user/store/build_store.sh || echo "WARN: 商店构建失败 —— 本次不会有 /bin/store" >&2
fi
if [ -f "$BUILD/store/store.elf" ] && [ -f "$BUILD/vpm/vpm.elf" ] && [ -f "$BUILD/vpmrepo/Packages" ]; then
    # ★ 必须带 --system/--disk：卷链的"最后一个 packer 负责重拼 sysdisk.img"，
    #   payload_embed_win.py 之后就从 sysdisk.img 里把卷抠出来写进 system.img。
    #   漏了这两个参数 = 商店只在 storeguivol.img 里、发货盘上根本没有 /bin/store
    #   （v0.12.19 第一跑就是这么踩到的：sysdisk 的卷扇区数还是上一版的大小）。
    "$PY" tools/vpm_pack_win.py --vol-in "$BUILD/browservol.img" --vol-out "$BUILD/storeguivol.img" \
          --vpm "$BUILD/vpm/vpm.elf" --repo "$BUILD/vpmrepo" --store "$BUILD/store/store.elf" \
          --system "$BUILD/system.img" --disk "$BUILD/sysdisk.img" || exit 1
    cp "$BUILD/storeguivol.img" "$BUILD/browservol.img"
else
    echo "WARN: 缺 build64/store/store.elf（或 vpm 产物）—— 本次没有 /bin/store" >&2
fi

# ★ v0.13.1（B2）：FHS 标准目录（/usr/sbin /usr/local/… /var/log /var/cache /var/tmp）
#   顺序纪律：**必须在 fhs_links 之前** —— `/sbin -> /usr/sbin` 的目标目录要先存在，
#   否则那条链接就是悬空的（B1 时 `/usr/sbin` 还不存在，只能打 WARN）。
#   本步只建 FHS 规定的空目录，**不碰任何既有目录与权限**；幂等（已存在就 SKIP）。
echo "==> FHS 标准目录（v0.13.1 B2：/usr/sbin /usr/local/* /var/log /var/cache /var/tmp）"
"$PY" tools/fhs_dirs_win.py --disk "$BUILD/sysdisk.img" || exit 1

# ★ v0.13.1（B1）：FHS 基础软链接（/bin /sbin /lib /lib64）
#   位置纪律：**必须排在所有 _pack_win.py 之后**。卷没有 dirent 表（目录 = "parent 相同的 inode 线性扫描"），
#   若先建 link 再让某个 packer 去 mkdirs("/bin") / put("/bin/…")，`tcc_pack_win.mkdirs` 的撞名保护会直接
#   RuntimeError（宁可构建失败，也不静默造出重名 inode 把 link 遮住）。
#   工具内部做**独立回读自证**（从卷字节重新解析每条 link 的 type/size/target），任一不符即 exit 1 —— 同
#   `vpm_check_elf.py` 的硬断言风格：不许"写进去了就当成功"。
#   附注（如实）：/bin 与 /lib 这两个名字在 kPathAlias 里还有前缀项，运行时 `/bin/x` 会**先**被别名改写成
#   `/usr/bin/x`（三层兜底第 1 层优先），所以这两个 link 目前是"地表/给外部工具与撤别名后用的"；
#   /sbin 与 /lib64 **不在**别名表里，它们的 link 才是运行时真的走 `path_resolve_raw` 中间段展开的路径。
echo "==> FHS 基础软链接（v0.13.1 B1：/bin /sbin /lib /lib64）"
"$PY" tools/fhs_links_win.py --disk "$BUILD/sysdisk.img" || exit 1

"$PY" tools/payload_embed_win.py --disk "$BUILD/sysdisk.img" --system "$BUILD/system.img" \
--parts-lba "$((RAW_LBA + RAW_SECTORS))" --out-sectors "$BUILD/sys_sectors.txt"
SYS_SECTORS=$(cat "$BUILD/sys_sectors.txt")
IMAGE_SECTORS=$((PAYLOAD_LBA + 1 + SYS_SECTORS))
echo "==> 生成载荷头（magic VIMTUPAY + 扇区数 + 载荷 LBA）"
"$PY" - "$BUILD/payload_hdr.bin" "$SYS_SECTORS" "$((PAYLOAD_LBA + 1))" <<'PYEOF'
import struct, sys
out, sectors, lba = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
buf = bytearray(512)
buf[0:8] = b"VIMTUPAY"
struct.pack_into("<III", buf, 8, sectors, lba, 0)
open(out, "wb").write(bytes(buf))
print("    payload_hdr: sectors=%d lba=%d -> %s" % (sectors, lba, out))
PYEOF

echo "==> 组装安装介质 $IMG（$IMAGE_SECTORS 扇区 = $((IMAGE_SECTORS / 2048)) MB）"
dd if=/dev/zero of="$IMG" bs=512 count="$IMAGE_SECTORS" status=none
dd if="$BUILD/boot.bin"        of="$IMG" conv=notrunc status=none
dd if="$BUILD/loader64.bin"    of="$IMG" seek=1 conv=notrunc status=none
dd if="$BUILD/kernel64.bin"    of="$IMG" seek="$KERNEL_LBA" conv=notrunc status=none

# ★ Ring 3 文字栈的同一条纪律：**内核二进制里不能出现 /bin/fontdemo.elf 与四份字库的字节**
#   （演示程序只从系统卷装载；字库只从系统卷读）。探针 = tools/probe64.py（共享探针选择器）：
#   中段 64 B 优先；判据见该文件头部注释 ⓪①②③④。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/fontdemo.elf"
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid \
      "$RES/font_bahnschrift.ttf" "$RES/font_simhei.ttf" "$RES/font_mono.ttf" "$RES/font_fallback.ttf"
dd if="$BUILD/payload_hdr.bin" of="$IMG" seek="$PAYLOAD_LBA" conv=notrunc status=none
dd if="$BUILD/system.img"      of="$IMG" seek="$((PAYLOAD_LBA + 1))" conv=notrunc status=none

echo "Image  OK. $IMG = $(stat -c%s "$IMG") bytes"
echo "          载荷：LBA $PAYLOAD_LBA(头) + $((PAYLOAD_LBA + 1))..$((PAYLOAD_LBA + SYS_SECTORS))（$SYS_SECTORS 扇区）"

# ★ 持久数据盘（v0.5.5）：与构建产物**解耦**，只初始化一次，之后重建绝不覆盖。
#   为什么必须单独一块：build64/sysdisk.img 是**构建产物**——本脚本的每一批 pack 都会用
#   "--disk sysdisk.img" 重拼它，跑一次 build64.sh 就把里面用户的文档/设置清成模板。
#   用户若就拿 sysdisk.img 当日常盘用，"重启（= 我又构建了一版）数据就丢"是必然的，
#   而不是内核写盘坏了（实测 vfs/config 写入都能跨重启存活，见 tests/persist64_test.py）。
#   规则：文件已存在就**原样保留**并如实打印大小；不存在才从本次 sysdisk.img 初始化一次。
PERSIST_IMG=vimtu64-64-disk.img
# ★ sidecar = "<版本> <sysdisk 的 sha256>"：同一版本号重建（开发期）也要跟随，
#   否则"我改完内核、版本号没变，日常盘还是老内核"（实测踩过：字体回退被 old disk 掩盖）。
PERSIST_STAMP="$VIMTUOS_VERSION $(sha256sum "$BUILD/sysdisk.img" | cut -d" " -f1)"
PERSIST_VER="$PERSIST_IMG.ver"          # 记录这块日常盘是用哪个版本/哪次构建初始化的
if [ ! -f "$PERSIST_IMG" ]; then
  cp "$BUILD/sysdisk.img" "$PERSIST_IMG"
  echo "$PERSIST_STAMP" > "$PERSIST_VER"
  echo "==> 持久数据盘 初始化 $PERSIST_IMG（从 $BUILD/sysdisk.img 复制一次；此后重建不再覆盖）"
else
  OLD_VER=$(cat "$PERSIST_VER" 2>/dev/null || echo "unknown")
  if [ "$OLD_VER" = "$PERSIST_STAMP" ]; then
    echo "==> 持久数据盘 保留 $PERSIST_IMG（$(stat -c%s "$PERSIST_IMG") 字节，版本 $OLD_VER 与本版一致，内含用户数据，不覆盖）"
  else
    # ★ v0.5.11 起：日常盘**跟随版本**。旧逻辑"存在就永不覆盖"导致用户永远在跑老系统
    #   （实测：2026-10-18 建的盘还是 v0.5.5，里面没有 /Wallpapers，也缺 v0.5.7/0.5.10/0.5.11 的修复）。
    #   这里把旧盘**改名备份**（数据一个字节都不删，可用 -drive 挂第二块盘读回来），再用本版 sysdisk 重建。
    BAK="$PERSIST_IMG.$OLD_VER.bak"
    if [ -e "$BAK" ]; then BAK="$PERSIST_IMG.$OLD_VER.$(date +%Y%m%d%H%M%S).bak"; fi
    mv "$PERSIST_IMG" "$BAK"
    cp "$BUILD/sysdisk.img" "$PERSIST_IMG"
    echo "$PERSIST_STAMP" > "$PERSIST_VER"
    echo "==> 持久数据盘 升级：旧盘（$OLD_VER，$(stat -c%s "$BAK") 字节）已备份为 $BAK"
    echo "    再用本版（$VIMTUOS_VERSION）sysdisk 重建 $PERSIST_IMG —— 旧盘里的数据仍可用 -drive 挂成第二块盘读回"
  fi
fi
echo "    日常使用（单盘，开箱即持久化）: qemu-system-x86_64 -drive format=raw,file=$PERSIST_IMG -m 512 -vga std -serial stdio"

echo "==> 生成 UEFI 的 ESP 镜像（FAT32 48MB，含 BOOTX64.EFI + 内核 + 载荷）"
"$PY" tools/make_esp.py "$BUILD/esp.img" "$BUILD/BOOTX64.EFI" "$BUILD/kernel64.bin" "$BUILD/system.img" "$BUILD/UEFI64.BIN"

echo "==> 生成 64 位安装 ISO（vimtu64-64.iso：BIOS 光盘 + U 盘 hybrid + UEFI 三种引导）"
"$PY" tools/make_iso64.py
echo
echo "启动安装介质: qemu-system-x86_64 -drive format=raw,file=$IMG -drive format=raw,file=target.img -boot order=c -m 512 -vga std -serial stdio"
echo "端到端安装测试: python tests/install_flow_test.py"

# ★ B-wm 的同一条纪律：**内核二进制里不能出现 /bin/wm.elf 的字节**（它只从系统卷装载）。
#   探针 = tools/probe64.py（共享探针选择器；中段 64 B 优先，与 /wlclient.elf 的判据完全相同）。
"$PY" tools/probe64.py --kernel "$BUILD/kernel64_os.bin" --mode mid "$BUILD/wm.elf"

