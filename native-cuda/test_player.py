"""Native playback integration tests. Opens a small Vulkan output window."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent
build = root / 'build'
mpv = build / 'mpv/mpv.exe'
libs, ff = (build / 'runtime.txt').read_text(encoding='utf8').splitlines()
os.environ['PATH'] = os.pathsep.join([libs, str(build/'deps/ucrt64/bin'), ff, os.environ['PATH']])


def play(clip, target, hw=True):
    subtitle = clip.with_suffix('.srt')
    subtitle.write_text('1\n00:00:00,050 --> 00:00:01,100\nFirst cue\n\n'
                        '2\n00:00:01,200 --> 00:00:02,700\nSecond cue\n', encoding='utf8')
    log = clip.with_suffix(f'.{target}.{int(hw)}.log')
    command = [str(mpv), '--no-config', '--no-terminal', '--no-input-terminal',
               '--vo=gpu-next', '--gpu-api=vulkan', '--ao=null', '--geometry=480x270',
               '--video-sync=display-resample', '--osd-level=3', '--osd-fractions=yes',
               '--osd-playing-msg=CUDA playback test', '--osd-playing-msg-duration=450',
               '--sub-auto=no', f'--sub-file={subtitle}',
               '--hwdec=nvdec' if hw else '--hwdec=no', f'--log-file={log}',
               f'--vf=vfg_cuda=target={target}:quality=medium', '--', str(clip)]
    result = subprocess.run(command, timeout=35, creationflags=subprocess.CREATE_NO_WINDOW)
    data = log.read_text(encoding='utf8', errors='replace')
    for line in data.splitlines():
        if '[i][vfg_cuda]' in line or '[w][vfg_cuda]' in line or '[e]' in line:
            print(line, flush=True)
    assert result.returncode == 0 and 'End of file' in data
    if not hw:
        assert 'VFG bypass' in data
        return
    assert 'Using hardware decoding (nvdec)' in data
    assert 'VFG bypass' not in data
    assert 'First Maxine frame generated' in data
    assert 'VO: [gpu-next]' in data
    assert 'cuda[p010]' in data if target == 120 else 'cuda[nv12]' in data
    if target == 120:
        assert '3840x2160 -> 1920x1080 P010 119.880 fps' in data
        assert 'bt.2020-ncl/bt.2020/pq' in data
    n = int(re.search(r'VFG generated (\d+) frames', data)[1])
    assert n == (284 if target == 120 else 142), n


def sample(folder, ten):
    clip = folder / ('10 bit & test.mkv' if ten else '8 bit test.mp4')
    spec = '3840x2160:rate=24000/1001' if ten else '1280x720:rate=24'
    codec = (['-c:v', 'hevc_nvenc', '-pix_fmt', 'p010le',
              '-bsf:v', 'hevc_metadata=colour_primaries=9:transfer_characteristics=16:matrix_coefficients=9']
             if ten else ['-c:v', 'libx264', '-preset', 'ultrafast'])
    subprocess.run([str(Path(ff)/'ffmpeg.exe'), '-nostdin', '-loglevel', 'error', '-f', 'lavfi',
                    '-i', f'testsrc2=size={spec}:duration=3', '-f', 'lavfi', '-i',
                    'anullsrc=r=48000:cl=stereo', '-shortest', '-c:a', 'aac', *codec,
                    '-g', '24', str(clip)], check=True, timeout=60)
    return clip


if __name__ == '__main__':
    assert (mpv.parent/'libass-9.dll').read_bytes() == (build/'deps/ucrt64/bin/libass-9.dll').read_bytes()
    for depth in ('0', '1'):
        subprocess.run([sys.executable, '-I', str(root/'test_engine.py'), depth],
                       check=True, timeout=30)
    with tempfile.TemporaryDirectory(dir=build) as temp:
        folder = Path(temp)
        h264 = sample(folder, False)
        play(h264, 60)
        play(sample(folder, True), 120)
        play(h264, 60, hw=False)
    print('CUDA engine, NVDEC, Vulkan, HDR tags and software bypass passed.')

