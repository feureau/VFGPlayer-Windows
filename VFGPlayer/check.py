"""Verify actual graph indexing with a tiny in-memory stand-in for VapourSynth."""
from fractions import Fraction
import os
import runpy
import sys
import types
import numpy as np

v = runpy.run_path('movie.vpy')


class Frame(list):
    props = {}

    def copy(self):
        return Frame([p.copy() for p in self])


class Clip(list):
    format = types.SimpleNamespace(id=1)
    width = height = 2

    @property
    def num_frames(self):
        return len(self)

    @property
    def std(self):
        return self

    @property
    def resize(self):
        return self

    def AssumeFPS(self, fpsnum, fpsden):
        self.fps = Fraction(fpsnum, fpsden)
        return self

    def Bicubic(self, format=None, **kwargs):
        out = Clip(self)
        out.format = types.SimpleNamespace(id=format or self.format.id)
        return out

    def __getitem__(self, key):
        x = super().__getitem__(key)
        if isinstance(key, slice):
            c = Clip(x)
            c.format = self.format
            return c
        return x


class Mock:
    def Interleave(self, clips, **kw):
        c = Clip(f for row in zip(*clips) for f in row)
        c.format = clips[0].format
        return c

    def ModifyFrame(self, clip, clips, selector):
        c = Clip(selector(i, pair) for i, pair in enumerate(zip(*clips)))
        c.format = clip.format
        return c


class Engine:
    def __init__(self, width, height, quality, encoding='RGB8', **kwargs):
        self.encoding = encoding

    def interpolate(self, i, a, b, rem, period):
        assert a[0][0, 0] == period * i and b[0][0, 0] == period * (i + 1)
        return np.full((3, 2, 2), i * period + rem)


sys.modules['vapoursynth'] = types.SimpleNamespace(
    core=types.SimpleNamespace(std=Mock()),
    YUV420P8=1,
    YUV420P10=10,
    RGB24=2,
    RGB30=30,
)
graph = v['graph']
graph.__globals__['Engine'] = Engine
os.environ.pop('VFG_SOURCE', None)
os.environ.pop('VFG_PROOF', None)

for encoding, src_fmt in (('RGB8', 1), ('RGB10A2', 10)):
    for target in (60, 120):
        os.environ.update(VFG_TARGET=str(target), VFG_MODE='MEDIUM', VFG_ENCODING=encoding)
        for source in (Fraction(24), Fraction(24000, 1001), Fraction(25), Fraction(30000, 1001), Fraction(30)):
            step, period, _ = v['plan'](target, source)
            dst = source * period / step
            frames = Clip(Frame([np.full((2, 2), period * i) for _ in range(3)]) for i in range(120))
            frames.format = types.SimpleNamespace(id=src_fmt)
            out = graph(frames, source)
            assert out.fps == dst, (out.fps, dst)
            assert out.format.id == src_fmt
            assert len(out) > 100
            assert all(f[0][0, 0] == n * step for n, f in enumerate(out))
            print(f'Mock graph OK {encoding} {source} -> {out.fps}')
