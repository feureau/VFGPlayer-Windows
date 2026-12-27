"""Stdlib-only mpv JSON IPC client and drop-rate step-down controller."""
import json
import os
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
    """Lightweight synchronous client for mpv's Windows named pipe IPC."""

    def __init__(self, pipe_path):
        self.pipe_path = pipe_path
        self._handle = None
        self._req_id = 1
        self._buf = b''

    def connect(self, timeout=15.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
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

    def _send(self, command):
        if self._handle is None:
            return None
        req_id = self._req_id
        self._req_id += 1
        payload = json.dumps({'command': command, 'request_id': req_id}).encode('utf-8') + b'\n'
        self._handle.write(payload)
        while True:
            while b'\n' in self._buf:
                line, self._buf = self._buf.split(b'\n', 1)
                if not line:
                    continue
                msg = json.loads(line.decode('utf-8', errors='replace'))
                if msg.get('request_id') == req_id:
                    return msg
            chunk = self._handle.read(4096)
            if not chunk:
                raise OSError('IPC pipe closed')
            self._buf += chunk

    def get_property(self, name):
        resp = self._send(['get_property', name])
        if resp and resp.get('error') == 'success':
            return resp.get('data')
        return None

    def show_text(self, text, duration_ms=3000):
        try:
            self._send(['show-text', text, str(int(duration_ms))])
        except OSError:
            pass

    def quit(self):
        try:
            self._send(['quit'])
        except OSError:
            pass


def monitor_session(proc, pipe_path, proof_path, target, quality, encoding='RGB8',
                    startup_timeout=45.0, poll_interval=1.0, on_log=None):
    """Monitor a filtered mpv process.

    Returns a dict: {'action': 'exit'|'retry_original'|'step_down',
                     'target': int|None, 'pos': float, 'code': int|None,
                     'proof_ok': bool, 'startup_ms': int|None}
    """
    client = MpvIpcClient(pipe_path)
    controller = StepDownController(target)
    started = time.monotonic()
    proof_ok = False
    startup_ms = None
    last_pos = 0.0
    announced_active = False

    if not client.connect(timeout=min(15.0, startup_timeout)):
        # mpv may have exited immediately or pipe failed to open.
        code = proc.poll()
        if code is None:
            code = proc.wait()
        return {
            'action': 'retry_original' if code != 0 else 'exit',
            'target': None,
            'pos': last_pos,
            'code': code,
            'proof_ok': False,
            'startup_ms': None,
        }

    try:
        client.show_text('Starting Maxine…', 15000)
        while proc.poll() is None:
            now = time.monotonic()
            if not proof_ok and os.path.exists(proof_path):
                proof_ok = True
                startup_ms = int((now - started) * 1000)
                if on_log:
                    on_log('filter_active', target=target, quality=quality, startup_ms=startup_ms)
            if proof_ok and not announced_active:
                announced_active = True
                depth = '10-bit' if str(encoding).upper() == 'RGB10A2' else '8-bit'
                client.show_text(
                    f'Maxine active · {target} fps target · {quality.title()} · {depth}',
                    3500,
                )

            try:
                pos = client.get_property('time-pos')
                if isinstance(pos, (int, float)) and pos >= 0:
                    if abs(float(pos) - last_pos) > 2.0:
                        controller.reset()
                    last_pos = float(pos)
                paused = bool(client.get_property('pause'))
            except OSError:
                break

            if not proof_ok and (now - started) > startup_timeout:
                if on_log:
                    on_log('filter_timeout', target=target, quality=quality, pos=last_pos)
                client.quit()
                proc.wait(timeout=10)
                return {
                    'action': 'retry_original',
                    'target': None,
                    'pos': last_pos,
                    'code': proc.returncode,
                    'proof_ok': False,
                    'startup_ms': None,
                }

            if proof_ok:
                try:
                    drops = int(client.get_property('frame-drop-count') or 0)
                    delayed = int(client.get_property('vo-delayed-frame-count') or 0)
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
                    client.quit()
                    try:
                        proc.wait(timeout=10)
                    except Exception:
                        proc.terminate()
                    return {
                        'action': 'step_down',
                        'target': decision,
                        'pos': last_pos,
                        'code': proc.returncode,
                        'proof_ok': True,
                        'startup_ms': startup_ms,
                    }

            time.sleep(poll_interval)
    finally:
        client.close()

    code = proc.wait()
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
