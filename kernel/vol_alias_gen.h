// ★ 自动生成，请勿手改 —— 真源是 tools/vol_alias.py
//   生成：py -3 tools/gen_vol_alias.py
//   为什么要有这层：这套映射原来手抄两份（内核 kPathAlias + 宿主 VOL_ALIAS），
//   已经脱节过（宿主有 /Wallpapers/ /Avatars/，内核没有）。现在两边都由真源生成/导入。
// ALIAS n=36
static const struct { const char* from; const char* to; } kPathAlias[] = {
    { "/musl_hello.elf", "/usr/share/demo/musl_hello.elf" },
    { "/dynhello.elf", "/usr/share/demo/dynhello.elf" },
    { "/filedemo.elf", "/usr/share/demo/filedemo.elf" },
    { "/proc64.elf", "/usr/share/demo/proc64.elf" },
    { "/pipe64.elf", "/usr/share/demo/pipe64.elf" },
    { "/xmmsse.elf", "/usr/share/demo/xmmsse.elf" },
    { "/evshm.elf", "/usr/share/demo/evshm.elf" },
    { "/sig64.elf", "/usr/share/demo/sig64.elf" },
    { "/epipe.elf", "/usr/share/demo/epipe.elf" },
    { "/hello.vap", "/usr/share/demo/hello.vap" },
    { "/hello.elf", "/usr/share/demo/hello.elf" },
    { "/spin.elf", "/usr/share/demo/spin.elf" },
    { "/hello", "/usr/share/demo/hello" },
    { "/etc/iconpack.bin", "/usr/share/vimtu/icons/iconpack.bin" },
    { "/etc/icon_mypc.bin", "/usr/share/vimtu/icons/icon_mypc.bin" },
    { "/etc/icon_term.bin", "/usr/share/vimtu/icons/icon_term.bin" },
    { "/etc/icon_start.bin", "/usr/share/vimtu/icons/icon_start.bin" },
    { "/etc/icon_recycle.bin", "/usr/share/vimtu/icons/icon_recycle.bin" },
    { "/etc/logo.bin", "/usr/share/vimtu/icons/logo.bin" },
    { "/Fonts-open/", "/usr/share/vimtu/fonts/" },
    { "/Wallpapers/", "/usr/share/vimtu/themes/wallpapers/" },
    { "/make-demo/", "/usr/share/demo/make-demo/" },
    { "/pexcorpus/", "/usr/share/vimtu/pexcorpus/" },
    { "/opt/vpkg/", "/var/vpkg/" },
    { "/Pictures/", "/usr/share/vimtu/samples/" },
    { "/Avatars/", "/usr/share/vimtu/themes/avatars/" },
    { "/opt/vpm/", "/var/lib/vpm/" },
    { "/System/", "/usr/share/vimtu/" },
    { "/Fonts/", "/usr/share/vimtu/fonts/" },
    { "/icons/", "/usr/share/vimtu/icons/" },
    { "/apps/", "/usr/share/applications/" },
    { "/www/", "/usr/share/www/" },
    { "/tcc/", "/usr/lib/tcc/" },
    { "/bin/", "/usr/bin/" },
    { "/lib/", "/usr/lib/" },
    { "/mpy/", "/usr/share/vimtu/mpy/" },
};
#define K_ALIAS_N ((uint32_t)(sizeof(kPathAlias) / sizeof(kPathAlias[0])))
