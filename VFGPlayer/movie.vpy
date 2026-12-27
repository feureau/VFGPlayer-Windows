"""Run with mpv's vapoursynth filter or python movie.vpy test / bench."""
from fractions import Fraction as F
import os
import threading
import time


def plan(target):
    # One cycle produces five outputs, consuming one or two source intervals.
    step = {60: 2, 120: 1}[target]
    return step, [divmod(i * step, 5) for i in range(5)]


def rate(header):
    for candidate in (F(24), F(24000, 1001)):
        if abs(float(header) - float(candidate)) < 0.001:
            return candidate
    raise ValueError("Need confirmed CFR 24 or 24000/1001. Check VFG_SOURCE.")


class Engine:
    def __init__(self, width, height, quality):
        import torch
        from nvvfx import VideoFrameGeneration as VFG
        torch.cuda.set_device(0)
        self.torch = torch
        self.stream = torch.cuda.Stream(device=0)
        self.ptr = self.stream.cuda_stream
        self.lock = threading.Lock()
        self.cache = {}
        self.fx = VFG(mode=VFG.Mode[quality], device=0,
                      automatic_shot_change_detection_enabled=True)
        self.fx.input_width = width
        self.fx.input_height = height
        self.fx.load(stream_ptr=self.ptr)

    def tensor(self, key, frame):
        import numpy as np
        if key not in self.cache:
            if len(self.cache) >= 4:
                del self.cache[next(iter(self.cache))]
            planes = np.stack([np.asarray(frame[i]) for i in range(3)])
            self.cache[key] = self.torch.from_numpy(planes).to(
                'cuda:0', dtype=self.torch.float32).div_(255).contiguous()
        return self.cache[key]

    def generate(self, a, b, fifth):
        # Caller holds lock and uses the same CUDA stream throughout.
        result = self.fx.run_at_timestep(a, b, fifth / 5.0,
                                        shot_change=False, non_blocking=False,
                                        stream_ptr=self.ptr)
        return self.torch.from_dlpack(getattr(result, 'image', result)).clone()

    def interpolate(self, index, left, right, fifth):
        t = self.torch
        with self.lock, t.cuda.device(0), t.cuda.stream(self.stream), t.inference_mode():
            a = self.tensor(index, left)
            b = self.tensor(index + 1, right)
            y = self.generate(a, b, fifth)
            return y.clamp_(0, 1).mul_(255).round_().byte().cpu().numpy()


def graph(source, header):
    import numpy as np
    import vapoursynth as vs
    core = vs.core
    target = int(os.getenv('VFG_TARGET', '60'))
    quality = os.getenv('VFG_MODE', 'MEDIUM').upper()
    src_rate = rate(F(os.environ['VFG_SOURCE']) if 'VFG_SOURCE' in os.environ else header)
    step, phases = plan(target)
    dst_rate = src_rate * 5 / step
    if source.format is None or source.format.id != vs.YUV420P8:
        raise ValueError("This example requires 8-bit planar 4:2:0 SDR input")
    if source.width % 2 or source.height % 2:
        raise ValueError("Need even dimensions")
    # mpv publishes an artificial clip length. Avoid overflowing Interleave.
    src = source[:min(source.num_frames, 10000000)]
    src = src.std.AssumeFPS(fpsnum=src_rate.numerator, fpsden=src_rate.denominator)
    rgb = src.resize.Bicubic(format=vs.RGB24, matrix_in_s='709', range_in_s='limited')
    engine = None if quality == 'HOLD' else Engine(src.width, src.height, quality)

    def lane(offset):
        return rgb[offset::step]

    # Build two synchronized streams of endpoints without recursive get_frame().
    # Do not request a future frame on an exact hit.
    lanes = [lane(i) for i in range(step + 1)]
    def weave(offsets):
        return core.std.Interleave([lanes[i] for i in offsets], modify_duration=False)
    left = weave([i for i, r in phases])
    right = weave([i + int(bool(r)) for i, r in phases])

    proof = os.getenv("VFG_PROOF")
    def render(n, f):
        nonlocal proof
        a, b = f
        i, fifth = phases[n % 5]
        if not fifth or engine is None or b.props.get('_SceneChangePrev', 0):
            return a
        pixels = engine.interpolate(n // 5 * step + i, a, b, fifth)
        out = a.copy()
        for p in range(3):
            np.copyto(np.asarray(out[p]), pixels[p])
        if proof and n == 1:
            with open(proof, 'w', encoding='ascii') as file:
                file.write(str(n))
            proof = None
        return out

    result = core.std.ModifyFrame(clip=left, clips=[left, right], selector=render)
    result = result.resize.Bicubic(format=vs.YUV420P8, matrix_s='709', range_s='limited')
    return result.std.AssumeFPS(fpsnum=dst_rate.numerator, fpsden=dst_rate.denominator)


def test():
    for src in (F(24), F(24000, 1001)):
        assert rate(float(src)) == src
        for goal in (60, 120):
            step, phases = plan(goal)
            dst = src * 5 / step
            calls = 0
            for n in range(goal * 1001):
                offset, rem = phases[n % 5]
                idx = n // 5 * step + offset
                assert idx * 5 + rem == n * step
                calls += bool(rem)
            assert calls == goal * 1001 * 4 // 5
            assert (n + 1) / dst == F((n + 1) * step, 5) / src
            print(src, '->', dst, 'OK', phases)


def bench(width, height, mode):
    import statistics
    engine = Engine(width, height, mode)
    t = engine.torch
    with t.cuda.stream(engine.stream), t.inference_mode():
        a = t.rand((3, height, width), device='cuda')
        b = a.roll(4, dims=2)
        engine.stream.synchronize()
        samples = []
        for k in range(240):
            start = time.perf_counter()
            y = engine.generate(a, b, k % 4 + 1)
            engine.stream.synchronize()
            elapsed = (time.perf_counter() - start) * 1000
            if k >= 40:
                samples.append(elapsed)
            del y
        print(width, height, mode, 'ms incl. clone and sync, mean/p50/p95/p99',
              *[round(x, 3) for x in (statistics.mean(samples),
                                      statistics.median(samples),
                                      sorted(samples)[189], sorted(samples)[197])])
    engine.fx.close()


if 'video_in' in globals():
    graph(video_in, container_fps).set_output()
elif __name__ == '__main__':
    import sys
    if sys.argv[1:] == ['test']:
        test()
    elif len(sys.argv) == 5 and sys.argv[1] == 'bench':
        bench(int(sys.argv[2]), int(sys.argv[3]), sys.argv[4].upper())
    else:
        sys.exit('python movie.vpy test | bench WIDTH HEIGHT MEDIUM')
