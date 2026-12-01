/* vpm64.ld - /bin/vpm 专用链接脚本（大映像基址 = 4GiB + 576 KiB = USER64_MMAP_VA64）
 *
 * 为什么必须用大映像基址（与 user/store/vpkg64.ld 同一条理由，见那里的详注）：
 *   kernel/elf64.cpp 的 e64_pick_main_layout64 对 ET_EXEC 有两条路：
 *     ① 段落在 4GiB..4GiB+64KiB -> 老装载区；
 *     ② 否则 -> 大映像：lo=4GiB、hi=USER64_LOADER_BIG_TOP_VA64（≈4GiB+990MiB），
 *        冲突由 e64_region_conflict64 挡（不得压 [栈..mmap) 与 DEV/SHM 窗）。
 *   vpm 的 .text+.rodata 一定超过 64 KiB，所以只能走 ②。
 *
 * 其余与 store64.ld / vpkg64.ld 一致：.text.start 第一、收 .l* 段、
 *   W^X 由 build_vpm.sh 的"没有任何一页同时 W 与 X"断言逐产物核验。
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
