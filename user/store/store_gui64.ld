/* store_gui64.ld - ★ v0.12.19：/bin/store（统一应用商店）专用链接脚本
 *
 * 基址 = 大映像（4GiB + 576 KiB），与 user/vpm/vpm64.ld、user/store/vpkg64.ld 同一条理由：
 *   kernel/elf64.cpp 的 e64_pick_main_layout64 对 ET_EXEC 有两条路 ——
 *     ① 段落在 4GiB..4GiB+64KiB -> 老装载区（64 KiB 窗口）；
 *     ② 否则 -> 大映像：lo = 4GiB、hi = USER64_LOADER_BIG_TOP_VA64（≈4GiB+1008 MiB），
 *        冲突由 e64_region_conflict64 挡（不得压 [栈..mmap) 与 DEV/SHM 窗）。
 *   商店要链 stb_truetype（font64.c，约 50 KiB 代码）+ 六个模块，**不可能**塞进 64 KiB，
 *   所以只能走 ②。这就是"能不能放下"的机制，不是拍脑袋。
 *
 * 其余与 store64.ld / vpm64.ld 一致：
 *   * `.text.start` 必须在最前面（user/lib/crt0.S 的 _start 是入口）；
 *   * 收 .l* 段（-mcmodel=large 生成的段）；
 *   * W^X 由 build_store.sh 的"没有任何一页同时 W 与 X"断言逐产物核验。
 */
ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)

SECTIONS {
    . = 0x0000000100090000 + SIZEOF_HEADERS;      /* 4GiB+576KiB = USER64_MMAP_VA64 */

    .text : ALIGN(16) {
        *(.text.start)                            /* crt0.S 的 _start 必须第一 */
        *(.text)
        *(.text.*)
        *(.ltext)
        *(.ltext.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata)
        *(.rodata.*)
        *(.lrodata)
        *(.lrodata.*)
    }

    .data : ALIGN(16) {
        *(.data)
        *(.data.*)
        *(.ldata)
        *(.ldata.*)
        *(.got)
        *(.got.plt)
    }

    .bss : ALIGN(16) {
        *(.bss)
        *(.bss.*)
        *(.lbss)
        *(.lbss.*)
        *(COMMON)
    }

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
        *(.rela*)
    }
}
