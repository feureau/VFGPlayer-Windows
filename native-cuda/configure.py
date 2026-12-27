from pathlib import Path
import shutil

ff=Path("FFmpeg-n8.0").resolve()
mpv=Path("mpv-0.41.0")
bin=Path(shutil.which("ffmpeg")).parent
pc=Path("ucrt64/lib/pkgconfig")
if not (ff/"libavutil/ffversion.h").exists():
    (ff/"libavutil/ffversion.h").write_text('#define FFMPEG_VERSION "8.0"\n')
if not (ff/"libavutil/avconfig.h").exists():
    (ff/"libavutil/avconfig.h").write_text("#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n")
for lib,version in dict(avcodec='62.11.100', avfilter='11.4.100',avformat='62.3.100',avutil='60.8.100',swscale='9.1.100',swresample='6.1.100').items():
    dll=lib+"-"+version.split('.')[0]+".dll"
    if not (bin/dll).exists(): raise FileNotFoundError(bin/dll)
    (pc/f'lib{lib}.pc').write_text(f"""Name: lib{lib}
Description: FFmpeg {lib}
Version: {version}
Cflags: -I"{ff.as_posix()}"
Libs: -L"{bin.as_posix()}" -l:{dll}
""")
for file,marker,insert in [('filters/user_filters.h','extern const struct mp_user_filter_entry vf_format;', 'extern const struct mp_user_filter_entry vf_vfg_cuda;'),('filters/user_filters.c','    &vf_format,','    &vf_vfg_cuda,'),('meson.build',"    'video/filter/vf_format.c',","    'video/filter/vf_vfg_cuda.c',")]:
    path=mpv/file
    src=path.read_text(encoding='utf8')
    if insert not in src:
        assert marker in src
        path.write_text(src.replace(marker,marker+'\n'+insert),encoding='utf8')
for name in ['vf_vfg_cuda.c','vfg.h']:
    shutil.copy2(Path(__file__).parent/name,mpv/'video/filter'/name)
