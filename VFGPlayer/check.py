"""Verify actual graph indexing with a tiny in-memory stand-in for VapourSynth."""
import runpy, types, sys, os
from fractions import Fraction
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
    def num_frames(self): return len(self)
    @property
    def std(self): return self
    @property
    def resize(self): return self
    def AssumeFPS(self, fpsnum, fpsden):
        self.fps = Fraction(fpsnum, fpsden)
        return self
    def Bicubic(self, **kwargs): return self
    def __getitem__(self, key):
        x = super().__getitem__(key)
        return Clip(x) if isinstance(key, slice) else x

class Mock:
    def Interleave(self, clips, **kw):
        return Clip(f for row in zip(*clips) for f in row)
    def ModifyFrame(self, clip, clips, selector):
        return Clip(selector(i, pair) for i, pair in enumerate(zip(*clips)))
class Engine:
    def __init__(self,*args): pass
    def interpolate(self, i, a, b, r):
        assert a[0][0,0] == 5*i and b[0][0,0] == 5*(i+1)
        return np.full((3,2,2), i*5+r)
sys.modules['vapoursynth'] = types.SimpleNamespace(core=types.SimpleNamespace(std=Mock()),YUV420P8=1,RGB24=2)
graph = v['graph']
graph.__globals__['Engine'] = Engine
os.environ.pop('VFG_SOURCE',None)
os.environ.pop('VFG_PROOF',None)
for target in (60,120):
    os.environ.update(VFG_TARGET=str(target), VFG_MODE='MEDIUM')
    for source in (Fraction(24), Fraction(24000,1001)):
        out = graph(Clip(Frame([np.full((2,2),5*i) for _ in range(3)]) for i in range(100)), source)
        assert out.fps == source*target/24
        assert len(out) > 200
        assert all(f[0][0,0] == n*120//target for n,f in enumerate(out))
        print('Mock graph OK',source, out.fps)
