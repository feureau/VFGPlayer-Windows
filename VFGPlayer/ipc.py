"""Stdlib-only mpv JSON IPC client and drop-rate step-down controller."""
import ctypes
import json
import msvcrt
import os
import subprocess
import time


class StepDownController:
    """Steps down 120 -> 60 -> original after two consecutive 10s windows > 1% drops."""

    def __init__(self, target, window_sec=10.0, drop_threshold=0.01, required_windows=2):
        self.target = target
        self.window_sec = window_sec
        self.drop_threshold = drop_threshold
        self.required_windows = required_windows
        self.bad_windows = 0
        self.window_start = None
        self.start_drops = None

    def next_target(self):
        if self.target == 120:
            return 60
        if self.target == 60:
            return None
        return None

    def reset(self):
        self.window_start = None
        self.start_drops = None
        self.bad_windows = 0

    def update(self, now, total_drops, paused=False):
        """Return new target (60 or None for original) when step-down triggers, else 'stay'."""
        if paused or total_drops is None or self.target is None:
            self.reset()
            return 'stay'
        if self.window_start is None:
            self.window_start = now
            self.start_drops = total_drops
            return 'stay'
        elapsed = now - self.window_start
        if elapsed < self.window_sec:
            return 'stay'
        delta_drops = max(0, total_drops - self.start_drops)
        expected_frames = max(1.0, self.target * elapsed)
        drop_ratio = delta_drops / expected_frames
        self.window_start = now
        self.start_drops = total_drops
        if drop_ratio > self.drop_threshold:
            self.bad_windows += 1
        else:
            self.bad_windows = 0
        if self.bad_windows >= self.required_windows:
            self.bad_windows = 0
            return self.next_target()
        return 'stay'


class MpvIpcClient:
    """Bounded synchronous client for mpv's Windows named pipe IPC."""

    def __init__(self, pipe_path, proc=None):
        self.pipe_path = pipe_path
        self._proc = proc
        self._handle = None
        self._req_id = 1
        self._buf = b''

    def connect(self, timeout=15.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self._proc is not None and self._proc.poll() is not None:
                return False
            try:
                self._handle = open(self.pipe_path, 'r+b', buffering=0)
                return True
            except OSError:
                time.sleep(0.15)
        return False

    def close(self):
        if self._handle is not None:
            try:
                self._handle.close()
            except OSError:
                pass
            self._handle = None

    def _read_chunk(self, deadline):
        kernel32 = ctypes.windll.kernel32
        handle = msvcrt.get_osfhandle(self._handle.fileno())
        avail = ctypes.c_uint32(0)
        while time.monotonic() < deadline:
            if self._proc is not None and self._proc.poll() is not None:
                raise OSError('mpv exited')
            ok = kernel32.PeekNamedPipe(
                ctypes.c_void_p(handle), None, 0, None, ctypes.byref(avail), None
            )
            if not ok:
                raise OSError('IPC pipe closed')
            if avail.value > 0:
                return self._handle.read(min(4096, avail.value))
            time.sleep(0.01)
        raise TimeoutError('IPC read timed out')

    def _send(self, command, timeout=2.0):
        if self._handle is None:
            return None
        req_id = self._req_id
        self._req_id += 1
        payload = json.dumps({'command': command, 'request_id': req_id}).encode('utf-8') + b'\n'
        self._handle.write(payload)
        deadline = time.monotonic() + timeout
        while True:
            while b'\n' in self._buf:
                line, self._buf = self._buf.split(b'\n', 1)
                if not line:
                    continue
                msg = json.loads(line.decode('utf-8', errors='replace'))
                if msg.get('request_id') == req_id:
                    return msg
            chunk = self._read_chunk(deadline)
            if not chunk:
                raise OSError('IPC pipe closed')
            self._buf += chunk

    def get_property(self, name, timeout=2.0):
        resp = self._send(['get_property', name], timeout=timeout)
        if resp and resp.get('error') == 'success':
            return resp.get('data')
        return None

    def show_text(self, text, duration_ms=3000):
        try:
            self._send(['show-text', text, str(int(duration_ms))])
        except (OSError, TimeoutError):
            pass

    def quit(self):
        try:
            self._send(['quit'])
        except (OSError, TimeoutError):
            pass


def _stop_mpv(proc, client=None, timeout=5.0):
    """Gracefully quit mpv, then terminate/kill if it remains unresponsive."""
    if client is not None:
        client.quit()
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.terminate()
        try:
            return proc.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            try:
                return proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                return proc.poll()


def monitor_session(proc, pipe_path, proof_path, target, quality, encoding='RGB8',
                    startup_timeout=45.0, poll_interval=1.0, on_log=None):
    """Monitor a filtered mpv process.

    Returns a dict: {'action': 'exit'|'retry_original'|'step_down',
                     'target': int|None, 'pos': float, 'code': int|None,
                     'proof_ok': bool, 'startup_ms': int|None}
    """
    client = MpvIpcClient(pipe_path, proc=proc)
    controller = StepDownController(target)
    started = time.monotonic()
    proof_ok = False
    startup_ms = None
    last_pos = 0.0
    announced_active = False

    if not client.connect(timeout=min(15.0, startup_timeout)):
        code = proc.poll()
        hung = code is None
        if hung:
            if on_log:
                on_log('ipc_connect_timeout', target=target, quality=quality)
            code = _stop_mpv(proc)
        return {
            'action': 'retry_original' if (hung or code != 0) else 'exit',
            'target': None,
            'pos': last_pos,
            'code': code,
            'proof_ok': False,
            'startup_ms': None,
        }

    try:
        client.show_text('Starting Maxine…', 15000)
        consecutive_timeouts = 0
        while proc.poll() is None:
            now = time.monotonic()
            if not proof_ok:
                if os.path.exists(proof_path):
                    proof_ok = True
                    startup_ms = int((now - started) * 1000)
                    if on_log:
                        on_log('filter_active', target=target, quality=quality, startup_ms=startup_ms)
                elif (now - started) > startup_timeout:
                    if on_log:
                        on_log('filter_timeout', target=target, quality=quality, pos=last_pos)
                    code = _stop_mpv(proc, client)
                    return {
                        'action': 'retry_original',
                        'target': None,
                        'pos': last_pos,
                        'code': code,
                        'proof_ok': False,
                        'startup_ms': None,
                    }
                else:
                    time.sleep(min(0.25, poll_interval))
                    continue

            if proof_ok and not announced_active:
                announced_active = True
                depth = '10-bit' if str(encoding).upper() == 'RGB10A2' else '8-bit'
                client.show_text(
                    f'Maxine active · {target} fps target · {quality.title()} · {depth}',
                    3500,
                )

            try:
                pos = client.get_property('time-pos', timeout=5.0)
                if isinstance(pos, (int, float)) and pos >= 0:
                    if abs(float(pos) - last_pos) > 2.0:
                        controller.reset()
                    last_pos = float(pos)
                paused = bool(client.get_property('pause', timeout=5.0))
                drops = int(client.get_property('frame-drop-count', timeout=5.0) or 0)
                delayed = int(client.get_property('vo-delayed-frame-count', timeout=5.0) or 0)
                consecutive_timeouts = 0
            except TimeoutError:
                consecutive_timeouts += 1
                if consecutive_timeouts >= 2:
                    if on_log:
                        on_log('ipc_timeout', target=target, quality=quality, pos=round(last_pos, 3))
                    code = _stop_mpv(proc, client)
                    return {
                        'action': 'retry_original',
                        'target': None,
                        'pos': last_pos,
                        'code': code,
                        'proof_ok': proof_ok,
                        'startup_ms': startup_ms,
                    }
                time.sleep(poll_interval)
                continue
            except OSError:
                break

            decision = controller.update(now, drops, paused=paused)
            if decision != 'stay':
                if on_log:
                    on_log(
                        'step_down',
                        from_target=target,
                        to_target=decision,
                        pos=round(last_pos, 3),
                        drops=drops,
                        delayed=delayed,
                    )
                code = _stop_mpv(proc, client)
                return {
                    'action': 'step_down',
                    'target': decision,
                    'pos': last_pos,
                    'code': code,
                    'proof_ok': True,
                    'startup_ms': startup_ms,
                }

            time.sleep(poll_interval)
    finally:
        client.close()

    code = proc.poll()
    if code is None:
        code = _stop_mpv(proc)
    if code != 0:
        return {
            'action': 'retry_original',
            'target': None,
            'pos': last_pos,
            'code': code,
            'proof_ok': proof_ok,
            'startup_ms': startup_ms,
        }
    return {
        'action': 'exit',
        'target': target,
        'pos': last_pos,
        'code': 0,
        'proof_ok': proof_ok,
        'startup_ms': startup_ms,
    }
