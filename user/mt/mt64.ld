/* mt64.ld - /bin/mtprobe 专用链接脚本（大映像基址 = 4GiB + 576 KiB = USER64_MMAP_VA64）
 *
 * 与 user/vpm/vpm64.ld **逐行同源**（只改文件头注释）。为什么不走 4GiB 起的老装载区：
 *   kernel/elf64.cpp 的 e64_pick_main_layout64 只把"段全落在 4GiB..4GiB+64KiB"的映像
 *   放进老装载区；多线程探针的 .text+.rodata 加上 40 份线程栈的描述信息一定超过 64 KiB，
 *   所以只能走大映像（lo=4GiB、hi=USER64_LOADER_BIG_TOP_VA64 ≈ 4GiB+990MiB，冲突由
 *   e64_region_conflict64 挡）。
 *
 * ★ 本探针的 .bss 特别大（40 × 16 KiB 线程栈 ≈ 640 KiB）：它是 **memsz > filesz** 的部分，
 *   由装载器清零（kernel/elf64.cpp 的 ".bss 清零"），不进文件字节 —— 所以 mtprobe.elf 仍然很小。
 *   W^X 由 user/mt/build_mt.sh 末尾的 tools/vpm_check_elf.py 逐产物核验。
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
