"""Windows double-click launcher. No media paths are passed to a shell."""
import ctypes
from datetime import datetime, timezone
from fractions import Fraction as F
import importlib.util
import json
import os
from pathlib import Path
import site
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

APP_DIR = Path(os.environ.get('LOCALAPPDATA') or str(ROOT)) / 'VFGPlayer'
PREF = APP_DIR / 'preferences.json'
LOG = ROOT / 'diagnostics.log'
APP = 'VFG Player'
EXE = ROOT / 'VFGPlayer.exe'
SCRIPT = ROOT / 'movie.vpy'
PID = 'VFGPlayer.Movie.1'
CAP = r'Software\VFGPlayer\Capabilities'
CLS = 'Software\\Classes\\'
EXT = ('.mkv', '.mp4')
MUTEX_NAME = r'Local\VFGPlayer.ActiveGPU'
ERROR_ALREADY_EXISTS = 183

# PyAV pixel format name -> (Maxine ImageEncoding, default_full_range)
FORMAT_MAP = {
    'yuv420p': ('RGB8', False),
    'yuvj420p': ('RGB8', True),
    'yuv422p': ('RGB8', False),
    'yuvj422p': ('RGB8', True),
    'yuv444p': ('RGB8', False),
    'yuvj444p': ('RGB8', True),
    'yuv420p10le': ('RGB10A2', False),
    'yuv422p10le': ('RGB10A2', False),
    'yuv444p10le': ('RGB10A2', False),
    'yuv420p12le': ('RGB10A2', False),
    'yuv422p12le': ('RGB10A2', False),
    'yuv444p12le': ('RGB10A2', False),
    'p010le': ('RGB10A2', False),
}

COMMON_RATES = (
    F(24000, 1001),
    F(24),
    F(25),
    F(30000, 1001),
    F(30),
    F(48000, 1001),
    F(48),
    F(50),
    F(60000, 1001),
    F(60),
)

# FFmpeg AVColorSpace -> VapourSynth matrix_s
MATRIX_MAP = {
    1: '709',
    4: 'fcc',
    5: '470bg',
    6: '170m',
    9: '2020ncl',
}

# FFmpeg AVColorTransferCharacteristic -> VapourSynth transfer_s
TRANSFER_MAP = {
    1: '709',
    4: '470m',
    5: '470bg',
    6: '601',
    14: '2020_10',
    15: '2020_12',
    16: 'st2084',   # HDR10 / PQ
    18: 'std-b67',  # HLG
}

# FFmpeg AVColorPrimaries -> VapourSynth primaries_s
PRIMARIES_MAP = {
    1: '709',
    4: '470m',
    5: '470bg',
    6: '170m',
    9: '2020',
}


def log_event(event, **fields):
    """Append a structured diagnostic record without media filenames."""
    try:
        APP_DIR.mkdir(parents=True, exist_ok=True)
        record = {'ts': datetime.now(timezone.utc).isoformat(timespec='seconds'), 'event': event}
        record.update(fields)
        with LOG.open('a', encoding='utf-8') as f:
            f.write(json.dumps(record, sort_keys=True) + '\n')
    except OSError:
        pass


def escape_mpv_filter_value(value):
    """Quote a path using mpv's fixed-length %N% syntax for --vf options."""
    text = str(value)
    byte_len = len(text.encode('utf-8'))
    return f'%{byte_len}%{text}'


def format_vf(script_path=SCRIPT):
    return (
        'vapoursynth=file='
        + escape_mpv_filter_value(script_path)
        + ':buffered-frames=8:concurrent-frames=6'
    )


def _candidate_site_dirs():
    dirs = []
    for getter in (site.getsitepackages,):
        try:
            dirs.extend(getter())
        except Exception:
            pass
    try:
        user_sp = site.getusersitepackages()
        if user_sp:
            dirs.append(user_sp)
    except Exception:
        pass
    spec = importlib.util.find_spec('vapoursynth')
    if spec and spec.origin:
        dirs.append(str(Path(spec.origin).resolve().parent))
    seen = set()
    result = []
    for d in dirs:
        p = Path(d)
        if p.exists() and str(p).lower() not in seen:
            seen.add(str(p).lower())
            result.append(p)
    return result


def find_vsscript():
    """Locate vsscript.dll in system/user site-packages without assuming a .venv."""
    for base in _candidate_site_dirs():
        found = list(base.rglob('vsscript.dll'))
        if found:
            return found[0]
    return None


def _needs_user_site(dll_path):
    try:
        user_sp = site.getusersitepackages()
        if user_sp:
            user_root = Path(user_sp).resolve()
            for mod_name in ('vapoursynth', 'nvvfx'):
                spec = importlib.util.find_spec(mod_name)
                if spec and spec.origin:
                    if user_root in Path(spec.origin).resolve().parents:
                        return True
            if dll_path and user_root in Path(dll_path).resolve().parents:
                return True
    except Exception:
        pass
    return False


def acquire_gpu_mutex():
    """Acquire a per-user named mutex for filtered GPU playback."""
    kernel32 = ctypes.windll.kernel32
    kernel32.CreateMutexW.restype = ctypes.c_void_p
    handle = kernel32.CreateMutexW(None, False, MUTEX_NAME)
    if not handle:
        return None
    if kernel32.GetLastError() == ERROR_ALREADY_EXISTS:
        kernel32.CloseHandle(ctypes.c_void_p(handle))
        return None
    return handle


def release_gpu_mutex(handle):
    if handle:
        ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(handle))


def registry(remove=False):
    import winreg as w

    def entry(key, name, value):
        if remove:
            try:
                with w.OpenKey(w.HKEY_CURRENT_USER, key, 0, w.KEY_SET_VALUE | w.KEY_QUERY_VALUE) as k:
                    if w.QueryValueEx(k, name)[0] == value:
                        w.DeleteValue(k, name)
            except FileNotFoundError:
                pass
        else:
            with w.CreateKey(w.HKEY_CURRENT_USER, key) as k:
                w.SetValueEx(k, name, 0, w.REG_SZ, value)

    prog = CLS + PID
    command_key = prog + r'\shell\open\command'
    cmd = '"' + str(EXE) + '" "%1"'
    try:
        with w.OpenKey(w.HKEY_CURRENT_USER, command_key) as k:
            if w.QueryValueEx(k, '')[0] != cmd:
                raise RuntimeError('Another copy is registered. Remove it from its original folder first.')
    except FileNotFoundError:
        if remove:
            print('No registration for this folder.')
            return
    entry(prog, '', 'VFG movie')
    entry(prog, 'PerceivedType', 'video')
    entry(prog + r'\Application', 'ApplicationName', APP)
    entry(prog + r'\DefaultIcon', '', f'"{EXE}",0')
    entry(prog + r'\ShellEx\{E357FCCD-A995-4576-B01F-234630154E96}', '', '{9DBD2C50-62AD-11D0-B806-00C04FD706EC}')
    entry(command_key, '', cmd)
    entry(CAP, 'ApplicationName', APP)
    entry(CAP, 'ApplicationDescription', 'Play movies with mpv and NVIDIA Maxine interpolation')
    entry(CAP, 'ApplicationIcon', f'"{EXE}",0')
    for ext in EXT:
        entry(CAP + r'\FileAssociations', ext, PID)
        entry(CLS + ext + r'\OpenWithProgids', PID, '')
    entry(r'Software\RegisteredApplications', APP, CAP)
    if remove:
        for path in (command_key, prog + r'\shell\open', prog + r'\shell', prog + r'\Application',
                     prog + r'\DefaultIcon', prog + r'\ShellEx\{E357FCCD-A995-4576-B01F-234630154E96}',
                     prog + r'\ShellEx', prog, CAP + r'\FileAssociations', CAP, r'Software\VFGPlayer'):
            try:
                with w.OpenKey(w.HKEY_CURRENT_USER, path) as k:
                    empty = w.QueryInfoKey(k)[:2] == (0, 0)
                if empty:
                    w.DeleteKey(w.HKEY_CURRENT_USER, path)
            except FileNotFoundError:
                pass
    ctypes.windll.shell32.SHChangeNotify(0x08000000, 0, None, None)


def _normalize_fps(fps):
    val = float(fps) if fps else 0.0
    if val < 8.0 or val > 240.0:
        return None
    for candidate in COMMON_RATES:
        if abs(val - float(candidate)) < 0.002:
            return candidate
    return F(fps).limit_denominator(1001)


def _resolve_color_meta(fmt, w, h, matrix, transfer, primaries, rng):
    """Map FFmpeg color enums to VapourSynth strings, allowing safe defaults for untagged video."""
    _, default_full = FORMAT_MAP[fmt]
    is_hd = w >= 1280 or h >= 720
    if matrix in (0, 2):
        matrix_s = '709' if is_hd else '170m'
    elif matrix in MATRIX_MAP:
        matrix_s = MATRIX_MAP[matrix]
    else:
        return None, f'unsupported color matrix ({matrix})'

    if transfer in (0, 2):
        transfer_s = ''
    elif transfer in TRANSFER_MAP:
        transfer_s = TRANSFER_MAP[transfer]
    else:
        return None, f'unsupported color transfer ({transfer})'

    if primaries in (0, 2):
        primaries_s = ''
    elif primaries in PRIMARIES_MAP:
        primaries_s = PRIMARIES_MAP[primaries]
    else:
        primaries_s = ''

    if rng == 2 or default_full:
        range_s = 'full'
    elif rng in (0, 1):
        range_s = 'limited'
    else:
        range_s = 'limited'

    return {
        'matrix_s': matrix_s,
        'transfer_s': transfer_s,
        'primaries_s': primaries_s,
        'range_s': range_s,
    }, ''


def classify(fps, samples, return_meta=False):
    rate = _normalize_fps(fps)
    if not rate or len(samples) < 4:
        return (None, 'unconfirmed film rate', None) if return_meta else (None, 'unconfirmed film rate')
    start = samples[0][0]
    first_fmt = samples[0][1]
    first_w, first_h = samples[0][2], samples[0][3]
    if first_fmt not in FORMAT_MAP:
        reason = f'unsupported pixel format ({first_fmt})'
        return (None, reason, None) if return_meta else (None, reason)
    encoding, _ = FORMAT_MAP[first_fmt]
    color_meta = None
    for i, (stamp, fmt, w, h, interlaced, matrix, transfer, primaries, rng) in enumerate(samples):
        if fmt != first_fmt or interlaced or w % 2 or h % 2:
            reason = 'requires progressive even-sized video'
            return (None, reason, None) if return_meta else (None, reason)
        if (w, h) != (first_w, first_h):
            reason = 'midstream resolution change'
            return (None, reason, None) if return_meta else (None, reason)
        row_color, err = _resolve_color_meta(fmt, w, h, matrix, transfer, primaries, rng)
        if err:
            return (None, err, None) if return_meta else (None, err)
        if color_meta is None:
            color_meta = row_color
        elif row_color != color_meta:
            reason = 'midstream color change'
            return (None, reason, None) if return_meta else (None, reason)
        if abs(stamp - start - F(i) / rate) > F(2, 1000):
            reason = 'irregular timestamps'
            return (None, reason, None) if return_meta else (None, reason)
    meta = {'encoding': encoding, 'format': first_fmt, 'width': first_w, 'height': first_h, **color_meta}
    if return_meta:
        return str(rate), '', meta
    return str(rate), ''


def inspect_movie(path):
    import av
    with av.open(str(path)) as container:
        if len(container.streams.video) != 1:
            return None, 'multiple or missing video streams', None
        stream = container.streams.video[0]
        ctx = stream.codec_context
        avg_rate = stream.average_rate
        guessed_rate = getattr(stream, 'guessed_rate', None)
        if avg_rate and guessed_rate and abs(float(avg_rate) - float(guessed_rate)) > 0.05:
            return None, 'variable frame rate', None

        def _extract(frame):
            return (
                frame.pts * frame.time_base,
                frame.format.name,
                frame.width,
                frame.height,
                frame.interlaced_frame,
                int(frame.colorspace),
                int(getattr(frame, 'color_trc', ctx.color_trc)),
                int(getattr(frame, 'color_primaries', ctx.color_primaries)),
                int(frame.color_range),
            )

        frames = []
        for frame in container.decode(stream):
            if frame.pts is None:
                break
            frames.append(_extract(frame))
            if len(frames) == 24:
                break
        rate, reason, meta = classify(avg_rate or 0, frames, return_meta=True)
        if not rate:
            return None, reason, None

        # Mid-file sanity check for VFR or format/color changes on long seekable clips.
        if container.duration and container.duration > 20_000_000:
            try:
                container.seek(container.duration // 2)
                mid = []
                for frame in container.decode(stream):
                    if frame.pts is None:
                        break
                    mid.append(_extract(frame))
                    if len(mid) == 6:
                        break
                if len(mid) >= 4:
                    mid_rate, _, mid_meta = classify(avg_rate or 0, mid, return_meta=True)
                    if (
                        not mid_rate
                        or mid_meta['format'] != meta['format']
                        or (mid_meta['width'], mid_meta['height']) != (meta['width'], meta['height'])
                        or any(mid_meta[k] != meta[k] for k in ('matrix_s', 'transfer_s', 'primaries_s', 'range_s'))
                    ):
                        return None, 'midstream format or rate change', None
            except Exception:
                pass

        return rate, reason, meta


def command(cfg, path, rate, reason='', proof=None, target_override=None,
            start_pos=None, ipc_pipe=None, script_path=SCRIPT, meta=None):
    env = os.environ.copy()
    for k in (
        'VFG_SOURCE', 'VFG_MODE', 'VFG_TARGET', 'VFG_PROOF', 'VFG_LOG',
        'VFG_ENCODING', 'VFG_MATRIX', 'VFG_RANGE', 'VFG_TRANSFER', 'VFG_PRIMARIES',
        'VFG_MAX_WIDTH', 'VFG_MAX_HEIGHT',
    ):
        env.pop(k, None)
    args = [
        cfg['mpv'], '--no-config', '--load-scripts=no',
        '--interpolation=no', '--video-sync=display-resample',
        '--initial-audio-sync=yes', '--hr-seek=yes',
        '--audio-stream-silence=yes', '--framedrop=vo',
    ]
    if start_pos and start_pos > 0:
        args.append(f'--start={start_pos:.3f}')
    if ipc_pipe:
        args.append(f'--input-ipc-server={ipc_pipe}')
    target = int(target_override if target_override is not None else cfg['target'])
    meta = meta or {}
    encoding = str(meta.get('encoding', 'RGB8')).upper()
    if rate:
        dll = cfg['dll']
        path_parts = [str(Path(dll).parent), str(Path(sys.base_prefix)), env.get('PATH', '')]
        env.update(
            VFG_MODE=cfg['quality'],
            VFG_TARGET=str(target),
            VFG_SOURCE=rate,
            VFG_ENCODING=encoding,
            VFG_MATRIX=str(meta.get('matrix_s', '709')),
            VFG_RANGE=str(meta.get('range_s', 'limited')),
            VFG_TRANSFER=str(meta.get('transfer_s', '')),
            VFG_PRIMARIES=str(meta.get('primaries_s', '')),
            VFG_MAX_WIDTH=str(cfg.get('max_width', 1920)),
            VFG_MAX_HEIGHT=str(cfg.get('max_height', 1080)),
            VFG_LOG=str(LOG),
            VSSCRIPT_PATH=dll,
            PATH=os.pathsep.join(path_parts),
        )
        if not _needs_user_site(dll):
            env['PYTHONNOUSERSITE'] = '1'
        else:
            env.pop('PYTHONNOUSERSITE', None)
        args.extend(['--hwdec=auto-copy', '--vf=' + format_vf(script_path)])
        delay_ms = int(cfg.get('audio_delay_ms') or 0)
        if delay_ms:
            args.append(f'--audio-delay={delay_ms / 1000.0:.3f}')
        dst_fps = (F(target * 1000, 1001) if F(rate).denominator == 1001 else F(target))
        depth = '10-bit' if encoding == 'RGB10A2' else '8-bit'
        label = 'Starting Maxine…' if ipc_pipe else (
            f'Maxine target {float(dst_fps):g} fps | {cfg["quality"]} | {depth}'
        )
    else:
        label = 'Original fps | ' + reason
    if proof:
        env['VFG_PROOF'] = str(proof)
    if proof and not ipc_pipe:
        args.extend(['--terminal=yes', '--vo=null', '--audio=no', '--frames=8', '--untimed'])
    else:
        args.extend(['--osd-playing-msg=' + label, '--osd-playing-msg-duration=3000'])
    return args + ['--', str(path)], env


def execute(cfg, path, rate, reason='', proof=None, log=None, meta=None):
    args, env = command(cfg, path, rate, reason, proof, meta=meta)
    return subprocess.run(
        args,
        cwd=ROOT,
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=log or subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
        creationflags=subprocess.CREATE_NO_WINDOW,
        timeout=240 if proof else None,
    ).returncode


def smoke(cfg):
    log_path = ROOT / 'setup.log'
    with tempfile.TemporaryDirectory() as tmp:
        clip = Path(tmp) / 'sample.y4m'
        proof = Path(tmp) / 'generated.txt'
        with clip.open('wb') as f:
            f.write(b'YUV4MPEG2 W1280 H720 F24:1 Ip A1:1 C420jpeg\n')
            for n in range(32):
                row = bytes([40]) * (100 + n * 8) + bytes([200]) * 140 + bytes([40]) * (1040 - n * 8)
                f.write(b'FRAME\n' + row * 720 + bytes([128]) * (1280 * 360))
        with log_path.open('wb') as log:
            code = execute(cfg, clip, '24', proof=proof, log=log)
        if code or not proof.exists():
            log_event('smoke_failed', code=code, proof_exists=proof.exists())
            raise RuntimeError(
                f'mpv did not confirm a generated frame. See {log_path}. '
                'Check mpv VapourSynth support, the driver and Python installation.'
            )
    log_event('smoke_passed', target=cfg.get('target'), quality=cfg.get('quality'))


def load_preferences():
    if PREF.exists():
        return json.loads(PREF.read_text('utf8'))
    legacy = ROOT / 'preferences.json'
    if legacy.exists():
        return json.loads(legacy.read_text('utf8'))
    return {}


def save_preferences(cfg):
    APP_DIR.mkdir(parents=True, exist_ok=True)
    PREF.write_text(json.dumps(cfg, indent=2), 'utf8')


def preferences(setup):
    import shutil
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    cfg = load_preferences()
    if setup:
        dll = find_vsscript()
        if not dll:
            raise RuntimeError('vsscript.dll missing in Python site-packages. Check the VapourSynth installation.')
        cfg['dll'] = str(dll)
        mpv = ROOT / 'mpv' / 'mpv.exe'
        candidate = cfg.get('mpv') or (str(mpv) if mpv.exists() else shutil.which('mpv.exe'))
        if not candidate:
            candidate = filedialog.askopenfilename(title='Choose the 64-bit mpv.exe', filetypes=[('mpv', 'mpv.exe')])
        if not candidate:
            raise RuntimeError('No mpv executable selected.')
        cfg['mpv'] = str(Path(candidate).resolve())
        vf_help = subprocess.run(
            [cfg['mpv'], '--no-config', '--vf=help'],
            capture_output=True,
            text=True,
            creationflags=subprocess.CREATE_NO_WINDOW,
            timeout=15,
        )
        if vf_help.returncode or 'vapoursynth' not in vf_help.stdout.lower():
            raise RuntimeError(
                f"Selected mpv.exe ({cfg['mpv']}) does not report VapourSynth filter support. "
                'Install a 64-bit mpv build with VapourSynth enabled.'
            )
    root = tk.Tk()
    root.title(APP)
    root.resizable(False, False)
    panel = ttk.Frame(root, padding=22)
    panel.pack()
    ttk.Label(panel, text='Movie playback', font=('Segoe UI', 15, 'bold')).pack(anchor='w')
    choices = []
    for title, options, key, state in [
        ('Target frame rate', ['60', '120'], 'target', 'readonly'),
        ('Model', ['MEDIUM', 'LOW', 'HIGH'], 'quality', 'readonly'),
        ('Audio delay (ms)', ['0', '-100', '-200', '-300', '-400', '-500', '100', '200'], 'audio_delay_ms', 'normal'),
    ]:
        ttk.Label(panel, text=title).pack(anchor='w', pady=(12, 3))
        box = ttk.Combobox(panel, state=state, values=options, width=34)
        box.set(str(cfg.get(key, options[0])))
        box.pack()
        choices.append(box)
    ttk.Label(panel, text='Supports 8-bit SDR and 10/12-bit SDR/HDR via Maxine.').pack(pady=14)
    accepted = []

    def save():
        cfg.update(
            target=int(choices[0].get()),
            quality=choices[1].get(),
            audio_delay_ms=int(choices[2].get() or 0),
        )
        accepted.append(True)
        root.destroy()

    ttk.Button(panel, text='Test and register' if setup else 'Save', command=save).pack(fill='x')
    root.mainloop()
    if not accepted:
        return
    if setup:
        print('Testing a 720p clip through mpv and Maxine. Please wait...', flush=True)
        smoke(cfg)
    save_preferences(cfg)
    if setup:
        registry()
        messagebox.showinfo(
            APP,
            'Generated a test frame. Choose VFG Player for .mkv and .mp4 in Windows Default apps. '
            'You can also use Open with > Always.\n\n'
            'File Explorer video thumbnails are registered (press F5 in File Explorer if needed).',
        )
        os.startfile('ms-settings:defaultapps?registeredAppUser=VFG%20Player')


def play(path):
    import ipc

    cfg = load_preferences()
    if not cfg.get('mpv') or not cfg.get('dll'):
        raise RuntimeError('VFG Player is not configured yet. Run Setup.cmd first.')
    meta = None
    if path.suffix.lower() not in EXT:
        rate, reason = None, 'other file type'
    else:
        try:
            rate, reason, meta = inspect_movie(path)
        except Exception as exc:
            rate, reason, meta = None, 'probe unavailable (' + type(exc).__name__ + ')', None

    if rate and float(F(rate)) >= float(cfg['target']):
        reason = 'already at or above target rate'
        rate = None

    if not rate:
        log_event('play_original', reason=reason)
        code = execute(cfg, path, None, reason)
        if code:
            log_event('mpv_error', mode='original', code=code)
            raise RuntimeError('mpv could not play this file. Exit code ' + str(code))
        return

    mutex = acquire_gpu_mutex()
    if mutex is None:
        log_event('gpu_busy')
        from tkinter import messagebox
        if messagebox.askyesno(APP, 'Another VFG session is using the GPU. Play at original frame rate?'):
            code = execute(cfg, path, None, 'GPU busy')
            if code:
                raise RuntimeError('mpv could not play this file. Exit code ' + str(code))
        return

    target = int(cfg['target'])
    quality = cfg['quality']
    encoding = meta.get('encoding', 'RGB8')
    start_pos = 0.0
    retried_original = False
    try:
        while target is not None:
            if float(F(rate)) >= float(target):
                break
            pipe_path = rf'\\.\pipe\vfgplayer-{os.getpid()}-{target}'
            with tempfile.TemporaryDirectory() as tmp:
                proof_path = Path(tmp) / 'active.txt'
                args, env = command(
                    cfg, path, rate, proof=proof_path,
                    target_override=target, start_pos=start_pos, ipc_pipe=pipe_path, meta=meta,
                )
                log_event(
                    'play_filtered',
                    source_rate=rate,
                    target=target,
                    quality=quality,
                    encoding=encoding,
                    matrix=meta.get('matrix_s'),
                    transfer=meta.get('transfer_s') or 'default',
                    start_pos=round(start_pos, 2),
                )
                proc = subprocess.Popen(
                    args,
                    cwd=ROOT,
                    env=env,
                    stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=subprocess.CREATE_NO_WINDOW,
                )
                outcome = ipc.monitor_session(
                    proc, pipe_path, str(proof_path), target, quality,
                    encoding=encoding, on_log=log_event,
                )
            if outcome['action'] == 'exit':
                return
            if outcome['action'] == 'step_down':
                start_pos = outcome['pos']
                target = outcome['target']
                continue
            if outcome['action'] == 'retry_original':
                start_pos = outcome['pos']
                retried_original = True
                log_event('retry_original', code=outcome['code'], proof_ok=outcome['proof_ok'], pos=round(start_pos, 2))
                break
    finally:
        release_gpu_mutex(mutex)

    reason = 'filter fallback' if retried_original else 'stepped down'
    args, env = command(cfg, path, None, reason=reason, start_pos=start_pos)
    code = subprocess.run(
        args,
        cwd=ROOT,
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        creationflags=subprocess.CREATE_NO_WINDOW,
    ).returncode
    if code:
        log_event('mpv_error', mode='fallback', code=code)
        raise RuntimeError('mpv could not play this file. Exit code ' + str(code))


if __name__ == '__main__':
    try:
        action = sys.argv[1]
        if action == 'play':
            play(Path(sys.argv[2]))
        elif action == 'remove':
            registry(True)
            print('Registration removed. You may now delete the player folder.')
        elif action in ('settings', 'setup'):
            preferences(action == 'setup')
    except Exception as exc:
        log_event('fatal_error', error_type=type(exc).__name__, detail=str(exc))
        if sys.stderr:
            import traceback
            traceback.print_exc()
        ctypes.windll.user32.MessageBoxW(None, str(exc), APP, 16)
        sys.exit(1)
