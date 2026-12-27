from pathlib import Path
from fractions import Fraction as F
from unittest.mock import patch
import player as p

for fps in (F(24),F(24000,1001)):
    rows = [(round(1000*i/fps)/1000,'yuv420p',1920,1080,False,1,1,1,1) for i in range(24)]
    assert p.classify(fps, rows)==(str(fps),'')
    assert not p.classify(25,rows)[0]
    for pos,value in [(0,5),(1,'yuv420p10le'),(4,True),(5,9),(6,16),(8,2)]:
        bad=list(rows)
        last=list(bad[-1])
        last[pos]=value
        bad[-1]=tuple(last)
        assert not p.classify(fps,bad)[0]
    for target in (60,120):
        cfg=dict(target=target,quality='MEDIUM',mpv='mpv.exe',dll='vs/vsscript.dll')
        path=Path('D:/My films/ภาพ & 100% (2026).mkv')
        args,env=p.command(cfg,path,str(fps))
        assert args[-2:]==['--',str(path)] and '--vf='+p.VF in args
        assert env['VFG_SOURCE']==str(fps) and env['VFG_TARGET']==str(target)
        args,env=p.command(cfg,path,None,'other')
        assert '--vf='+p.VF not in args and 'VFG_SOURCE' not in env

def fake(cfg,path,rate,reason='',proof=None,log=None):
    assert path.stat().st_size > 44_000_000
    assert path.open('rb').read(9)==b'YUV4MPEG2'
    proof.write_text('1')
    return 0

import tempfile
with tempfile.TemporaryDirectory() as folder,patch.object(p,'ROOT',Path(folder)):
    with patch.object(p,'execute',fake):
        p.smoke(cfg)
    with patch.object(p,'execute',return_value=0):
        try:
            p.smoke(cfg)
        except RuntimeError:
            pass
        else:
            raise AssertionError('Missing marker accepted')
print('Rate, fallback, paths and simulated registration gate passed')
