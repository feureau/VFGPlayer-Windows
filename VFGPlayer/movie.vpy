"""Run with mpv's vapoursynth filter or python movie.vpy test / bench."""
import atexit
from fractions import Fraction as F
import os
import sys
import threading
import time
import types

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

# ITU-R (Kr, Kb) luma coefficients for non-constant-luminance Y'CbCr
MATRIX_COEFFS = {
    '709': (0.2126, 0.0722),
    '2020ncl': (0.2627, 0.0593),
    '170m': (0.2990, 0.1140),
    '470bg': (0.2990, 0.1140),
    'fcc': (0.3000, 0.1100),
}

_STORE_KEY = '_vfgplayer_engine_store'


def compute_output_size(width, height, max_width=1920, max_height=1080):
    """Downscale proportionally to fit within (max_width, max_height), even dimensions.

    Never upscales. Pass 0 for max_width/max_height to keep native resolution.
    """
    if not max_width and not max_height:
        return width, height
    mw = max_width or width
    mh = max_height or height
    if width <= mw and height <= mh:
        return width, height
    scale = min(mw / width, mh / height)
    out_w = max(2, int(round(width * scale / 2.0)) * 2)
    out_h = max(2, int(round(height * scale / 2.0)) * 2)
    return out_w, out_h


def rate(header):
    """Snap a stream fps to a canonical rational rate, or accept a valid CFR."""
    val = float(header)
    if val <= 0:
        raise ValueError("Invalid non-positive frame rate.")
    for candidate in COMMON_RATES:
        if abs(val - float(candidate)) < 0.002:
            return candidate
    if val < 8 or val > 240:
        raise ValueError(f"Unsupported frame rate: {header}")
    return F(header).limit_denominator(1001)


def target_rate(src_rate, target):
    """Preserve NTSC 1000/1001 cadence when src_rate is an NTSC fractional rate."""
    if src_rate.denominator == 1001:
        return F(int(target) * 1000, 1001)
    return F(int(target))


def plan(target, src_rate=F(24)):
    """Compute exact (step, period, phases) for src_rate -> target fps."""
    dst = target_rate(src_rate, target)
    if src_rate >= dst:
        return 1, 1, [(0, 0)]
    ratio = (src_rate / dst).limit_denominator(60)
    step = ratio.numerator
    period = ratio.denominator
    phases = [divmod(i * step, period) for i in range(period)]
    return step, period, phases


def pack_rgb10a2(torch_mod, planes_cuda):
    """Pack (3, H, W) CUDA tensor with values in [0, 1023] to NVCV_RGB10A2 uint32 (H, W).

    Layout: bits [9:0] R, [19:10] G, [29:20] B, [31:30] A (3 = opaque).
    """
    p = planes_cuda.to(dtype=torch_mod.int32).clamp_(0, 1023)
    packed = p[0] | (p[1] << 10) | (p[2] << 20) | (3 << 30)
    return packed.view(torch_mod.uint32).contiguous()


def unpack_rgb10a2(torch_mod, packed_u32_cuda):
    """Unpack (H, W) NVCV_RGB10A2 uint32 CUDA tensor to (3, H, W) uint16 numpy array."""
    v = packed_u32_cuda.view(torch_mod.int32)
    r = v & 0x3FF
    g = (v >> 10) & 0x3FF
    b = (v >> 20) & 0x3FF
    return torch_mod.stack((r, g, b), dim=0).to(torch_mod.uint16).cpu().numpy()


class Engine:
    """GPU-resident FP16 YUV <-> RGB + optional downscale + Maxine VFG engine."""

    def __init__(self, width, height, quality, encoding='RGB8',
                 matrix_s='709', range_s='limited', bits=8, sub_w=1, sub_h=1,
                 out_width=None, out_height=None):
        import torch
        import torch.nn.functional as F_nn
        from nvvfx import VideoFrameGeneration as VFG
        from nvvfx.effects.image_encoding import ImageEncoding

        torch.cuda.set_device(0)
        self.torch = torch
        self.F_nn = F_nn
        self.width = width
        self.height = height
        self.out_width = out_width or width
        self.out_height = out_height or height
        self.resized = (self.out_width != width or self.out_height != height)
        self.in_cw = width >> sub_w
        self.in_ch = height >> sub_h
        self.out_cw = self.out_width >> sub_w
        self.out_ch = self.out_height >> sub_h
        self.sub_w = sub_w
        self.sub_h = sub_h
        self.bits = bits
        self.encoding = encoding.upper()
        self.stream = torch.cuda.Stream(device=0)
        self.ptr = self.stream.cuda_stream
        self.lock = threading.Lock()
        self.cache = {}
        self._next_shot_change = True
        self.log_path = os.getenv('VFG_LOG')
        self._perf_count = 0
        self._perf_h2d_ms = 0.0
        self._perf_vfg_ms = 0.0
        self._perf_d2h_ms = 0.0
        self._perf_total_ms = 0.0
        self._perf_hits = 0
        self._perf_wall_start = time.perf_counter()

        # Precompute YUV <-> RGB constants
        kr, kb = MATRIX_COEFFS.get(matrix_s, MATRIX_COEFFS['709'])
        kg = 1.0 - kr - kb
        self.kr = kr
        self.kg = kg
        self.kb = kb
        self.v_to_r = 2.0 * (1.0 - kr)
        self.u_to_b = 2.0 * (1.0 - kb)
        self.u_to_g = -2.0 * kb * (1.0 - kb) / kg
        self.v_to_g = -2.0 * kr * (1.0 - kr) / kg
        self.by_to_u = 0.5 / (1.0 - kb)
        self.ry_to_v = 0.5 / (1.0 - kr)

        scale = float(1 << (bits - 8))
        self.max_val = float((1 << bits) - 1)
        if range_s == 'full':
            self.y_off = 0.0
            self.y_range = self.max_val
            self.c_off = float(1 << (bits - 1))
            self.c_range = self.max_val
        else:
            self.y_off = 16.0 * scale
            self.y_range = 219.0 * scale
            self.c_off = 128.0 * scale
            self.c_range = 224.0 * scale
        self.y_inv = 1.0 / self.y_range
        self.c_inv = 1.0 / self.c_range

        # Pinned host staging buffers in the native plane dtype (double-buffered H2D)
        dtype = torch.uint8 if bits == 8 else torch.uint16
        self.pin_in = [
            (
                torch.empty((height, width), dtype=dtype, pin_memory=True),
                torch.empty((self.in_ch, self.in_cw), dtype=dtype, pin_memory=True),
                torch.empty((self.in_ch, self.in_cw), dtype=dtype, pin_memory=True),
            )
            for _ in range(2)
        ]
        self.pin_in_events = [torch.cuda.Event(), torch.cuda.Event()]
        self._pin_in_idx = 0
        self.pin_out = (
            torch.empty((self.out_height, self.out_width), dtype=dtype, pin_memory=True),
            torch.empty((self.out_ch, self.out_cw), dtype=dtype, pin_memory=True),
            torch.empty((self.out_ch, self.out_cw), dtype=dtype, pin_memory=True),
        )

        # Maxine runs at the output (downscaled) resolution
        self.fx = VFG(
            mode=VFG.Mode[quality],
            device=0,
            image_encoding=ImageEncoding[self.encoding],
            automatic_shot_change_detection_enabled=True,
        )
        self.fx.input_width = self.out_width
        self.fx.input_height = self.out_height
        self.fx.load(stream_ptr=self.ptr)
        self._closed = False

    def reset_session(self):
        with self.lock:
            for ev in self.pin_in_events:
                ev.synchronize()
            self.cache.clear()
            self._next_shot_change = True
            self.log_path = os.getenv('VFG_LOG')
            self._perf_count = 0
            self._perf_h2d_ms = 0.0
            self._perf_vfg_ms = 0.0
            self._perf_d2h_ms = 0.0
            self._perf_total_ms = 0.0
            self._perf_hits = 0
            self._perf_wall_start = time.perf_counter()

    def close(self):
        if getattr(self, '_closed', True):
            return
        with self.lock:
            if self._closed:
                return
            self._closed = True
            try:
                self.cache.clear()
                self.fx.close()
            except Exception:
                pass

    def _downscale(self, plane, out_h, out_w):
        if plane.shape[0] == out_h and plane.shape[1] == out_w:
            return plane
        return self.F_nn.interpolate(
            plane.unsqueeze(0).unsqueeze(0),
            size=(out_h, out_w),
            mode='area',
        ).squeeze(0).squeeze(0)

    def _yuv_to_rgb(self, gy, gu, gv):
        t = self.torch
        F_nn = self.F_nn
        y = (gy.to(t.float16) - self.y_off) * self.y_inv
        u = (gu.to(t.float16) - self.c_off) * self.c_inv
        v = (gv.to(t.float16) - self.c_off) * self.c_inv
        if self.resized:
            y = self._downscale(y, self.out_height, self.out_width)
            u = self._downscale(u, self.out_ch, self.out_cw)
            v = self._downscale(v, self.out_ch, self.out_cw)
            out_dtype = t.uint8 if self.bits == 8 else t.uint16
            pass_yuv = (
                (y * self.y_range + self.y_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype),
                (u * self.c_range + self.c_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype),
                (v * self.c_range + self.c_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype),
            )
        else:
            pass_yuv = None
        if u.shape[0] != self.out_height or u.shape[1] != self.out_width:
            u = F_nn.interpolate(
                u.unsqueeze(0).unsqueeze(0), size=(self.out_height, self.out_width),
                mode='bilinear', align_corners=False,
            ).squeeze(0).squeeze(0)
            v = F_nn.interpolate(
                v.unsqueeze(0).unsqueeze(0), size=(self.out_height, self.out_width),
                mode='bilinear', align_corners=False,
            ).squeeze(0).squeeze(0)
        r = (y + self.v_to_r * v).clamp_(0.0, 1.0)
        g = (y + self.u_to_g * u + self.v_to_g * v).clamp_(0.0, 1.0)
        b = (y + self.u_to_b * u).clamp_(0.0, 1.0)
        if self.encoding == 'RGB10A2':
            ri = (r * 1023.0 + 0.5).to(t.int32)
            gi = (g * 1023.0 + 0.5).to(t.int32)
            bi = (b * 1023.0 + 0.5).to(t.int32)
            rgb = (ri | (gi << 10) | (bi << 20) | (3 << 30)).view(t.uint32).contiguous()
        else:
            rgb = t.stack((r, g, b), dim=0).float().contiguous()
        return rgb, pass_yuv

    def _rgb_to_yuv(self, rgb_cuda):
        t = self.torch
        F_nn = self.F_nn
        if self.encoding == 'RGB10A2':
            p = rgb_cuda.view(t.int32)
            r = (p & 0x3FF).to(t.float16) * (1.0 / 1023.0)
            g = ((p >> 10) & 0x3FF).to(t.float16) * (1.0 / 1023.0)
            b = ((p >> 20) & 0x3FF).to(t.float16) * (1.0 / 1023.0)
        else:
            rgb_h = rgb_cuda.to(t.float16)
            r = rgb_h[0].clamp_(0.0, 1.0)
            g = rgb_h[1].clamp_(0.0, 1.0)
            b = rgb_h[2].clamp_(0.0, 1.0)
        y = self.kr * r + self.kg * g + self.kb * b
        u = (b - y) * self.by_to_u
        v = (r - y) * self.ry_to_v
        if self.sub_w or self.sub_h:
            kernel = (1 << self.sub_h, 1 << self.sub_w)
            u = F_nn.avg_pool2d(u.unsqueeze(0).unsqueeze(0), kernel).squeeze(0).squeeze(0)
            v = F_nn.avg_pool2d(v.unsqueeze(0).unsqueeze(0), kernel).squeeze(0).squeeze(0)
        out_dtype = t.uint8 if self.bits == 8 else t.uint16
        yo = (y * self.y_range + self.y_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype)
        uo = (u * self.c_range + self.c_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype)
        vo = (v * self.c_range + self.c_off + 0.5).clamp_(0.0, self.max_val).to(out_dtype)
        return yo, uo, vo

    def tensor(self, key, frame):
        import numpy as np

        if key in self.cache:
            self._perf_hits += 1
            return self.cache[key]
        if len(self.cache) >= 4:
            del self.cache[next(iter(self.cache))]
        idx = self._pin_in_idx
        self._pin_in_idx ^= 1
        slot = self.pin_in[idx]
        ev = self.pin_in_events[idx]
        ev.synchronize()
        for i in range(3):
            np.copyto(slot[i].numpy(), np.asarray(frame[i]))
        gy = slot[0].to('cuda:0', non_blocking=True)
        gu = slot[1].to('cuda:0', non_blocking=True)
        gv = slot[2].to('cuda:0', non_blocking=True)
        ev.record(self.stream)
        self.cache[key] = self._yuv_to_rgb(gy, gu, gv)
        return self.cache[key]

    def passthrough_into(self, index, frame, dst_frame):
        """Write downscaled source frame into dst_frame thread-safely under lock."""
        import numpy as np

        t = self.torch
        with self.lock, t.cuda.device(0), t.cuda.stream(self.stream), t.inference_mode():
            rgb, pass_yuv = self.tensor(index, frame)
            yo, uo, vo = pass_yuv if pass_yuv is not None else self._rgb_to_yuv(rgb)
            self.pin_out[0].copy_(yo, non_blocking=True)
            self.pin_out[1].copy_(uo, non_blocking=True)
            self.pin_out[2].copy_(vo, non_blocking=True)
            self.stream.synchronize()
            for p in range(3):
                np.copyto(np.asarray(dst_frame[p]), self.pin_out[p].numpy())

    def generate(self, a, b, timestep, shot_change=False):
        # Caller holds lock and uses the same CUDA stream throughout.
        result = self.fx.run_at_timestep(
            a, b, float(timestep),
            shot_change=bool(shot_change), non_blocking=False,
            stream_ptr=self.ptr,
        )
        return self.torch.from_dlpack(getattr(result, 'image', result)).clone()

    def _log_perf(self):
        if not self.log_path or self._perf_count < 50:
            return
        import json
        from datetime import datetime, timezone

        n = float(self._perf_count)
        wall = max(1e-6, time.perf_counter() - self._perf_wall_start)
        rec = {
            'ts': datetime.now(timezone.utc).isoformat(timespec='seconds'),
            'event': 'perf',
            'calls': self._perf_count,
            'calls_per_s': round(n / wall, 2),
            'mean_total_ms': round(self._perf_total_ms / n, 2),
            'mean_h2d_ms': round(self._perf_h2d_ms / n, 2),
            'mean_vfg_ms': round(self._perf_vfg_ms / n, 2),
            'mean_d2h_ms': round(self._perf_d2h_ms / n, 2),
            'cache_hit_pct': round(100.0 * self._perf_hits / (n * 2.0), 1),
            'w': self.out_width,
            'h': self.out_height,
            'src_w': self.width,
            'src_h': self.height,
            'enc': self.encoding,
        }
        try:
            with open(self.log_path, 'a', encoding='utf-8') as f:
                f.write(json.dumps(rec, sort_keys=True) + '\n')
        except OSError:
            pass
        self._perf_count = 0
        self._perf_h2d_ms = 0.0
        self._perf_vfg_ms = 0.0
        self._perf_d2h_ms = 0.0
        self._perf_total_ms = 0.0
        self._perf_hits = 0
        self._perf_wall_start = time.perf_counter()

    def interpolate_into(self, index, left, right, rem, period, dst_frame):
        """Interpolate and copy result into dst_frame thread-safely under lock."""
        import numpy as np

        t = self.torch
        with self.lock, t.cuda.device(0), t.cuda.stream(self.stream), t.inference_mode():
            t0 = time.perf_counter()
            a, _ = self.tensor(index, left)
            b, _ = self.tensor(index + 1, right)
            t1 = time.perf_counter()
            shot = self._next_shot_change
            self._next_shot_change = False
            y = self.generate(a, b, rem / float(period), shot_change=shot)
            t2 = time.perf_counter()
            yo, uo, vo = self._rgb_to_yuv(y)
            self.pin_out[0].copy_(yo, non_blocking=True)
            self.pin_out[1].copy_(uo, non_blocking=True)
            self.pin_out[2].copy_(vo, non_blocking=True)
            self.stream.synchronize()
            for p in range(3):
                np.copyto(np.asarray(dst_frame[p]), self.pin_out[p].numpy())
            t3 = time.perf_counter()
            self._perf_count += 1
            self._perf_h2d_ms += (t1 - t0) * 1000.0
            self._perf_vfg_ms += (t2 - t1) * 1000.0
            self._perf_d2h_ms += (t3 - t2) * 1000.0
            self._perf_total_ms += (t3 - t0) * 1000.0
            self._log_perf()

    def interpolate(self, index, left, right, rem, period):
        t = self.torch
        with self.lock, t.cuda.device(0), t.cuda.stream(self.stream), t.inference_mode():
            a, _ = self.tensor(index, left)
            b, _ = self.tensor(index + 1, right)
            shot = self._next_shot_change
            self._next_shot_change = False
            y = self.generate(a, b, rem / float(period), shot_change=shot)
            yo, uo, vo = self._rgb_to_yuv(y)
            self.pin_out[0].copy_(yo, non_blocking=True)
            self.pin_out[1].copy_(uo, non_blocking=True)
            self.pin_out[2].copy_(vo, non_blocking=True)
            self.stream.synchronize()
            return tuple(p.numpy().copy() for p in self.pin_out)


_REAL_ENGINE = Engine


def _get_store():
    store = sys.modules.get(_STORE_KEY)
    if store is None:
        store = types.SimpleNamespace(key=None, engine=None, lock=threading.Lock())
        sys.modules[_STORE_KEY] = store

        def _close_store():
            with store.lock:
                if store.engine is not None:
                    store.engine.close()
                    store.engine = None
                    store.key = None

        atexit.register(_close_store)
    return store


def get_engine(width, height, quality, encoding='RGB8',
               matrix_s='709', range_s='limited', bits=8, sub_w=1, sub_h=1,
               out_width=None, out_height=None):
    """Return a cached Engine matching the stream config, resetting it for a new seek."""
    out_w = out_width or width
    out_h = out_height or height
    key = (width, height, out_w, out_h, quality, encoding.upper(),
           matrix_s, range_s, bits, sub_w, sub_h)
    store = _get_store()
    with store.lock:
        if store.engine is not None and store.key == key and isinstance(store.engine, _REAL_ENGINE):
            store.engine.reset_session()
            return store.engine
        if store.engine is not None:
            store.engine.close()
            store.engine = None
            store.key = None
        eng = _REAL_ENGINE(
            width, height, quality,
            encoding=encoding, matrix_s=matrix_s, range_s=range_s,
            bits=bits, sub_w=sub_w, sub_h=sub_h,
            out_width=out_w, out_height=out_h,
        )
        store.key = key
        store.engine = eng
        return eng


def _compute_output_duration(a_num, a_den, b_num, b_den, rem, step, period, dst_rate):
    if a_num > 0 and a_den > 0:
        if rem + step <= period:
            return F(a_num, a_den) * F(step, period)
        bn = b_num if (b_num > 0 and b_den > 0) else a_num
        bd = b_den if (b_num > 0 and b_den > 0) else a_den
        return (
            F(a_num, a_den) * F(period - rem, period)
            + F(bn, bd) * F(rem + step - period, period)
        )
    return F(dst_rate.denominator, dst_rate.numerator)


def _set_output_duration(out, a, b, rem, step, period, dst_rate):
    a_num = int(a.props.get('_DurationNum', 0))
    a_den = int(a.props.get('_DurationDen', 0))
    b_num = int(b.props.get('_DurationNum', 0))
    b_den = int(b.props.get('_DurationDen', 0))
    dur = _compute_output_duration(a_num, a_den, b_num, b_den, rem, step, period, dst_rate)
    out.props['_DurationNum'] = dur.numerator
    out.props['_DurationDen'] = dur.denominator


def graph(source, header):
    import numpy as np
    import vapoursynth as vs

    core = vs.core
    target = int(os.getenv('VFG_TARGET', '60'))
    quality = os.getenv('VFG_MODE', 'MEDIUM').upper()
    encoding = os.getenv('VFG_ENCODING', 'RGB8').upper()
    matrix_s = os.getenv('VFG_MATRIX', '709')
    range_s = os.getenv('VFG_RANGE', 'limited')
    max_height = int(os.getenv('VFG_MAX_HEIGHT', '1080'))
    max_width = int(os.getenv('VFG_MAX_WIDTH', '1920'))

    src_rate = rate(F(os.environ['VFG_SOURCE']) if 'VFG_SOURCE' in os.environ else header)
    step, period, phases = plan(target, src_rate)
    dst_rate = src_rate * period / step

    if source.format is None:
        raise ValueError("Source clip has no format metadata")
    if source.width % 2 or source.height % 2:
        raise ValueError("Need even dimensions")

    bits = getattr(source.format, 'bits_per_sample', 10 if encoding == 'RGB10A2' else 8)
    sub_w = getattr(source.format, 'subsampling_w', 1)
    sub_h = getattr(source.format, 'subsampling_h', 1)

    # mpv publishes an artificial clip length. Avoid overflowing Interleave.
    src = source[:min(source.num_frames, 10000000)]
    if step == 1 and period == 1:
        return src

    out_w, out_h = compute_output_size(src.width, src.height, max_width, max_height)
    resized = (out_w != src.width or out_h != src.height)

    if quality == 'HOLD':
        engine = None
    elif Engine is _REAL_ENGINE:
        engine = get_engine(
            src.width, src.height, quality,
            encoding=encoding, matrix_s=matrix_s, range_s=range_s,
            bits=bits, sub_w=sub_w, sub_h=sub_h,
            out_width=out_w, out_height=out_h,
        )
    else:
        engine = Engine(
            src.width, src.height, quality,
            encoding=encoding, matrix_s=matrix_s, range_s=range_s,
            bits=bits, sub_w=sub_w, sub_h=sub_h,
            out_width=out_w, out_height=out_h,
        )

    def lane(offset):
        return src[offset::step]

    # Build two synchronized streams of endpoints without recursive get_frame().
    # Do not request a future frame on an exact hit.
    lanes = [lane(i) for i in range(step + 1)]

    def weave(offsets):
        return core.std.Interleave([lanes[i] for i in offsets], modify_duration=False)

    left = weave([i for i, r in phases])
    right = weave([i + int(bool(r)) for i, r in phases])

    proof = os.getenv("VFG_PROOF")
    proof_lock = threading.Lock()

    if resized:
        dst_base = core.std.BlankClip(clip=left, width=out_w, height=out_h)
        dst_base = core.std.CopyFrameProps(dst_base, left)
        clips = [left, right, dst_base]
    else:
        dst_base = left
        clips = [left, right]

    def render(n, f):
        nonlocal proof
        a, b = f[0], f[1]
        i, rem = phases[n % period]
        src_idx = n // period * step + i
        if not rem or engine is None or b.props.get('_SceneChangePrev', 0):
            out = f[2].copy() if resized else a.copy()
            if resized and engine is not None:
                engine.passthrough_into(src_idx, a, out)
            _set_output_duration(out, a, b, rem, step, period, dst_rate)
            return out
        out = f[2].copy() if resized else a.copy()
        if hasattr(engine, 'interpolate_into'):
            engine.interpolate_into(src_idx, a, b, rem, period, out)
        else:
            pixels = engine.interpolate(src_idx, a, b, rem, period)
            for p in range(3):
                np.copyto(np.asarray(out[p]), pixels[p])
        _set_output_duration(out, a, b, rem, step, period, dst_rate)
        if proof and n >= 1:
            with proof_lock:
                if proof:
                    with open(proof, 'w', encoding='ascii') as file:
                        file.write(str(n))
                    proof = None
        return out

    result = core.std.ModifyFrame(clip=dst_base, clips=clips, selector=render)
    if Engine is _REAL_ENGINE:
        return result
    return result.std.AssumeFPS(fpsnum=dst_rate.numerator, fpsden=dst_rate.denominator)


def test():
    assert compute_output_size(3840, 1716, 1920, 1080) == (1920, 858)
    assert compute_output_size(3840, 2160, 1920, 1080) == (1920, 1080)
    assert compute_output_size(1920, 1080, 1920, 1080) == (1920, 1080)
    assert compute_output_size(1280, 720, 1920, 1080) == (1280, 720)
    assert compute_output_size(3840, 1716, 0, 0) == (3840, 1716)

    # Exact duration preservation for non-uniform source durations (e.g. MP4 edit-list/timebase jitter)
    d0, d1 = F(41, 1000), F(43, 1000)
    step60, period60, phases60 = plan(60, F(24))
    sum60 = sum(
        _compute_output_duration(
            (d0 if i == 0 else d1).numerator, (d0 if i == 0 else d1).denominator,
            d1.numerator, d1.denominator,
            rem, step60, period60, F(60),
        )
        for i, rem in phases60
    )
    assert sum60 == d0 + d1, (sum60, d0 + d1)

    step120, period120, phases120 = plan(120, F(24))
    sum120 = sum(
        _compute_output_duration(
            d0.numerator, d0.denominator,
            d1.numerator, d1.denominator,
            rem, step120, period120, F(120),
        )
        for _, rem in phases120
    )
    assert sum120 == d0, (sum120, d0)
    for src in (F(24), F(24000, 1001), F(25), F(30000, 1001), F(30)):
        assert rate(float(src)) == src
        for goal in (60, 120):
            step, period, phases = plan(goal, src)
            dst = src * period / step
            calls = 0
            limit = period * 100
            for n in range(limit):
                offset, rem = phases[n % period]
                idx = n // period * step + offset
                assert idx * period + rem == n * step
                calls += bool(rem)
            assert (n + 1) / dst == F((n + 1) * step, period) / src
            print(src, '->', dst, f'OK (step={step}, period={period}, calls={calls}/{limit})')


def bench(width, height, mode, encoding='RGB8'):
    import statistics

    engine = Engine(width, height, mode, encoding=encoding)
    t = engine.torch
    with t.cuda.stream(engine.stream), t.inference_mode():
        if encoding.upper() == 'RGB10A2':
            a_i = t.randint(0, 1 << 30, (height, width), dtype=t.int32, device='cuda')
            b_i = a_i.roll(4, dims=1)
            a, b = a_i.view(t.uint32), b_i.view(t.uint32)
        else:
            a = t.rand((3, height, width), device='cuda')
            b = a.roll(4, dims=2)
        engine.stream.synchronize()
        samples = []
        for k in range(240):
            start = time.perf_counter()
            y = engine.generate(a, b, (k % 4 + 1) / 5.0)
            engine.stream.synchronize()
            elapsed = (time.perf_counter() - start) * 1000
            if k >= 40:
                samples.append(elapsed)
            del y
        print(
            width, height, mode, encoding,
            'ms incl. clone and sync, mean/p50/p95/p99',
            *[round(x, 3) for x in (
                statistics.mean(samples),
                statistics.median(samples),
                sorted(samples)[189],
                sorted(samples)[197],
            )],
        )
    engine.close()


if 'video_in' in globals():
    graph(video_in, container_fps).set_output()
elif __name__ == '__main__':
    import sys

    if sys.argv[1:] == ['test']:
        test()
    elif len(sys.argv) in (5, 6) and sys.argv[1] == 'bench':
        enc = sys.argv[5].upper() if len(sys.argv) == 6 else 'RGB8'
        bench(int(sys.argv[2]), int(sys.argv[3]), sys.argv[4].upper(), enc)
    else:
        sys.exit('python movie.vpy test | bench WIDTH HEIGHT MEDIUM [RGB8|RGB10A2]')
