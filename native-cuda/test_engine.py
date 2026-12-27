"""Exercise the compiled C ABI on synthetic CUDA surfaces, without mpv."""
import ctypes as c
from pathlib import Path
import os
import sys

ptr, i, fl = c.c_void_p, c.c_int, c.c_float

class Surface(c.Structure):
    _fields_ = [('y',ptr),('uv',ptr),('yp',i),('cp',i)]

class Config(c.Structure):
    _fields_ = [('ctx',ptr)] + [(key,i) for key in 'w h ow oh ten full quality'.split()] + [('kr',fl),('kb',fl)]

def check(status):
    if status:
        raise RuntimeError(f'CUDA status {status}')

def test(ten):
    driver = c.WinDLL("nvcuda.dll")
    check(driver.cuInit(0))
    ctx = ptr()
    check(driver.cuCtxCreate_v2(c.byref(ctx),4,0))
    lib = c.CDLL(str(Path(__file__).resolve().parent/'build/mpv/vfg_cuda.dll'))
    lib.vfg_init.restype = ptr
    lib.vfg_close.restype = None
    buf = c.create_string_buffer(512)
    conf = Config(ctx,1280,720,1280,720,ten,0,1,.2126,.0722)
    engine = ptr(lib.vfg_init(c.byref(conf),buf,len(buf)))
    if not engine: raise RuntimeError(buf.value)
    planes = []
    pitch=1280*(1+ten)
    for val in [70,110,0]:
        p=ptr()
        check(driver.cuMemAlloc_v2(c.byref(p),pitch*1080))
        planes.append(Surface(p,p.value+pitch*720,pitch,pitch))
        check(driver.cuMemsetD8_v2(p,val,pitch*720))
        check(driver.cuMemsetD8_v2(ptr(p.value+pitch*720),128,pitch*360))
    try:
        for phase in (0.,.25,.5,.75):
            status=lib.vfg_run(engine,*(c.byref(x) for x in planes),c.c_int64(0),fl(phase),buf,len(buf))
            if status: raise RuntimeError(buf.value)
            code = c.c_ushort()
            check(driver.cuMemcpyDtoH_v2(c.byref(code),ptr(planes[2].y),2))
            y = code.value >> 8 if ten else code.value & 255
            print('P010' if ten else 'NV12',phase,y,flush=True)
            assert 60 <= y <= 120
    finally:
        lib.vfg_close(engine)
        for plane in planes: check(driver.cuMemFree_v2(ptr(plane.y)))
        check(driver.cuCtxDestroy_v2(ctx))

if __name__ == '__main__':
    test(int(sys.argv[1]))

