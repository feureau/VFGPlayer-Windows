from fractions import Fraction as F
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

import ipc
import player as p

# --- Classifier & format tests ---
for fps in (F(24), F(24000, 1001), F(25), F(30000, 1001), F(30)):
    # 8-bit SDR
    rows = [(round(1000 * i / fps) / 1000, 'yuv420p', 1920, 1080, False, 1, 1, 1, 1) for i in range(24)]
    rate, reason, meta = p.classify(fps, rows, return_meta=True)
    assert rate == str(fps) and reason == '' and meta['encoding'] == 'RGB8' and meta['matrix_s'] == '709'

    # 8-bit 4:2:2 / 4:4:4
    for fmt in ('yuv422p', 'yuv444p', 'yuvj420p'):
        r2 = [(t, fmt, 1920, 1080, False, 1, 1, 1, 1) for t, *_ in rows]
        rate, reason, meta = p.classify(fps, r2, return_meta=True)
        assert rate == str(fps) and meta['encoding'] == 'RGB8'

    # 10-bit / 12-bit SDR & HDR10 / HLG
    for fmt in ('yuv420p10le', 'yuv422p10le', 'yuv444p10le', 'yuv420p12le', 'p010le'):
        r10 = [(t, fmt, 3840, 1716, False, 1, 2, 1, 1) for t, *_ in rows]
        rate, reason, meta = p.classify(fps, r10, return_meta=True)
        assert rate == str(fps) and meta['encoding'] == 'RGB10A2' and meta['matrix_s'] == '709'

    # HDR10 (BT.2020 + PQ)
    rhdr = [(t, 'yuv420p10le', 3840, 2160, False, 9, 16, 9, 1) for t, *_ in rows]
    rate, reason, meta = p.classify(fps, rhdr, return_meta=True)
    assert rate == str(fps) and meta['encoding'] == 'RGB10A2'
    assert meta['matrix_s'] == '2020ncl' and meta['transfer_s'] == 'st2084' and meta['primaries_s'] == '2020'

    # HLG (BT.2020 + ARIB STD-B67)
    rhlg = [(t, 'yuv420p10le', 3840, 2160, False, 9, 18, 9, 1) for t, *_ in rows]
    rate, reason, meta = p.classify(fps, rhlg, return_meta=True)
    assert meta['transfer_s'] == 'std-b67'

    # Untagged HD defaults to 709; untagged SD defaults to 170m
    r_untagged_hd = [(t, 'yuv420p10le', 1920, 1080, False, 2, 2, 2, 1) for t, *_ in rows]
    assert p.classify(fps, r_untagged_hd, return_meta=True)[2]['matrix_s'] == '709'
    r_untagged_sd = [(t, 'yuv420p', 720, 480, False, 2, 2, 2, 1) for t, *_ in rows]
    assert p.classify(fps, r_untagged_sd, return_meta=True)[2]['matrix_s'] == '170m'

    # Reject bad timestamps, interlaced, unsupported format/matrix/transfer, midstream resolution/color change
    for idx, pos, value in [(-1, 0, 5), (-1, 1, 'rgb24'), (-1, 4, True), (0, 5, 99), (0, 6, 99), (-1, 2, 1280), (-1, 5, 9)]:
        bad = list(rows)
        target_row = list(bad[idx])
        target_row[pos] = value
        bad[idx] = tuple(target_row)
        assert not p.classify(fps, bad)[0], f'Expected rejection for idx={idx}, pos={pos}, value={value}'

    for target in (60, 120):
        cfg = dict(target=target, quality='MEDIUM', mpv='mpv.exe', dll='vs/vsscript.dll', audio_delay_ms=-300)
        path = Path('D:/My films/ภาพ & 100% (2026).mkv')
        args, env = p.command(cfg, path, str(fps), meta={'encoding': 'RGB10A2', 'matrix_s': '2020ncl', 'transfer_s': 'st2084', 'primaries_s': '2020', 'range_s': 'limited'})
        assert args[-2:] == ['--', str(path)]
        assert any(a.startswith('--vf=vapoursynth=file=') for a in args)
        assert '--audio-delay=-0.300' in args
        assert env['VFG_SOURCE'] == str(fps) and env['VFG_TARGET'] == str(target)
        assert env['VFG_ENCODING'] == 'RGB10A2' and env['VFG_MATRIX'] == '2020ncl' and env['VFG_TRANSFER'] == 'st2084'
        args, env = p.command(cfg, path, None, 'other', start_pos=12.5)
        assert '--start=12.500' in args
        assert '--audio-delay=-0.300' not in args
        assert not any(a.startswith('--vf=') for a in args) and 'VFG_ENCODING' not in env

# --- Filter path escaping test ---
sample_vf = r'F:\My Videos\v1,2\movie.vpy'
escaped = p.escape_mpv_filter_value(sample_vf)
assert escaped == f'%{len(sample_vf.encode("utf-8"))}%{sample_vf}', escaped
assert 'vapoursynth=file=' in p.format_vf(Path(r'F:\GitHub\VFGPlayer-Windows\VFGPlayer\movie.vpy'))


# --- Smoke gate test ---
def fake(cfg, path, rate, reason='', proof=None, log=None, meta=None):
    assert path.stat().st_size > 44_000_000
    assert path.open('rb').read(9) == b'YUV4MPEG2'
    proof.write_text('1')
    return 0


with tempfile.TemporaryDirectory() as folder:
    fake_app_dir = Path(folder) / 'VFGPlayer'
    fake_app_dir.mkdir(parents=True, exist_ok=True)
    with patch.object(p, 'ROOT', fake_app_dir), patch.object(p, 'APP_DIR', fake_app_dir), patch.object(p, 'LOG', fake_app_dir / 'diagnostics.log'):
        with patch.object(p, 'execute', fake):
            p.smoke(cfg)
        assert (fake_app_dir / 'diagnostics.log').exists()
        with patch.object(p, 'execute', return_value=0):
            try:
                p.smoke(cfg)
            except RuntimeError:
                pass
            else:
                raise AssertionError('Missing marker accepted')

# --- StepDownController tests ---
ctrl = ipc.StepDownController(120, window_sec=10.0, drop_threshold=0.01, required_windows=2)
assert ctrl.update(0.0, 0) == 'stay'
assert ctrl.update(10.0, 20) == 'stay'
assert ctrl.update(20.0, 40) == 60

ctrl = ipc.StepDownController(120, window_sec=10.0, drop_threshold=0.01, required_windows=2)
assert ctrl.update(0.0, 0) == 'stay'
assert ctrl.update(10.0, 20) == 'stay'
assert ctrl.update(20.0, 22) == 'stay'
assert ctrl.update(30.0, 45) == 'stay'

ctrl = ipc.StepDownController(60, window_sec=10.0, drop_threshold=0.01, required_windows=2)
assert ctrl.update(0.0, 0) == 'stay'
assert ctrl.update(10.0, 10) == 'stay'
assert ctrl.update(20.0, 20) is None

assert ctrl.update(25.0, 50, paused=True) == 'stay'
assert ctrl.bad_windows == 0 and ctrl.window_start is None

# --- Bounded IPC cleanup & timeout recovery tests ---
hung_proc = MagicMock()
hung_proc.wait.side_effect = [
    subprocess.TimeoutExpired('mpv', 5),
    subprocess.TimeoutExpired('mpv', 3),
    -9,
]
hung_proc.poll.return_value = -9
fake_client = MagicMock()
assert ipc._stop_mpv(hung_proc, fake_client, timeout=0.1) == -9
fake_client.quit.assert_called_once()
hung_proc.terminate.assert_called_once()
hung_proc.kill.assert_called_once()

with tempfile.TemporaryDirectory() as folder:
    existing_proof = Path(folder) / 'proof.txt'
    existing_proof.write_text('1')
    timeout_proc = MagicMock()
    timeout_proc.poll.return_value = None
    timeout_proc.wait.side_effect = [0]
    with patch.object(ipc, 'MpvIpcClient') as mock_cls:
        inst = mock_cls.return_value
        inst.connect.return_value = True
        inst.get_property.side_effect = TimeoutError('IPC read timed out')
        res = ipc.monitor_session(
            timeout_proc, r'\\.\pipe\test', str(existing_proof),
            120, 'MEDIUM', poll_interval=0.01,
        )
        assert res['action'] == 'retry_original' and res['proof_ok'] is True
        assert inst.get_property.call_count == 2
        inst.quit.assert_called_once()
        inst.close.assert_called_once()

    startup_proc = MagicMock()
    startup_proc.poll.return_value = None
    startup_proc.wait.side_effect = [0]
    with patch.object(ipc, 'MpvIpcClient') as mock_cls:
        inst = mock_cls.return_value
        inst.connect.return_value = True
        res = ipc.monitor_session(
            startup_proc, r'\\.\pipe\test', str(Path(folder) / 'missing_proof.txt'),
            120, 'MEDIUM', startup_timeout=0.05, poll_interval=0.01,
        )
        assert res['action'] == 'retry_original' and res['proof_ok'] is False
        inst.quit.assert_called_once()
        inst.close.assert_called_once()

print('All-format, HDR, dynamic fps, escaping, smoke gate, step-down, and IPC recovery tests passed')
