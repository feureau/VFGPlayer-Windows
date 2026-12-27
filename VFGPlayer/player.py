"""Windows double-click launcher. No media paths are passed to a shell."""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from fractions import Fraction as F

ROOT = Path(__file__).resolve().parent
PREF = ROOT / 'preferences.json'
APP = 'VFG Player'
EXE = ROOT / 'VFGPlayer.exe'
PID = 'VFGPlayer.Movie.1'
CAP = r'Software\VFGPlayer\Capabilities'
CLS = 'Software\\Classes\\'
EXT = ('.mkv', '.mp4')
VF = 'vapoursynth=file=movie.vpy:buffered-frames=12:concurrent-frames=2'


def registry(remove=False):
    import winreg as w
    def entry(key, name, value):
        if remove:
            try:
                with w.OpenKey(w.HKEY_CURRENT_USER,key,0,w.KEY_SET_VALUE|w.KEY_QUERY_VALUE) as k:
                    if w.QueryValueEx(k,name)[0] == value:
                        w.DeleteValue(k,name)
            except FileNotFoundError:
                pass
        else:
            with w.CreateKey(w.HKEY_CURRENT_USER,key) as k:
                w.SetValueEx(k,name,0,w.REG_SZ,value)

    prog = CLS+PID
    command = prog+r'\shell\open\command'
    cmd = '"' + str(EXE) + '" "%1"'
    try:
        with w.OpenKey(w.HKEY_CURRENT_USER, command) as k:
            if w.QueryValueEx(k,'')[0] != cmd:
                raise RuntimeError('Another copy is registered. Remove it from its original folder first.')
    except FileNotFoundError:
        if remove:
            print('No registration for this folder.')
            return
    entry(prog,'','VFG movie')
    entry(prog+r'\Application','ApplicationName',APP)
    entry(prog+r'\DefaultIcon','',f'"{EXE}",0')
    entry(command,'',cmd)
    entry(CAP,'ApplicationName',APP)
    entry(CAP,'ApplicationDescription','Play movies with mpv and NVIDIA Maxine interpolation')
    entry(CAP,'ApplicationIcon',f'"{EXE}",0')
    for ext in EXT:
        entry(CAP+r'\FileAssociations',ext,PID)
        entry(CLS+ext+r'\OpenWithProgids',PID,'')
    entry(r'Software\RegisteredApplications',APP,CAP)
    if remove:
        for path in (command,prog+r'\shell\open',prog+r'\shell',prog+r'\Application',
                     prog+r'\DefaultIcon',prog,CAP+r'\FileAssociations',CAP,r'Software\VFGPlayer'):
            try:
                with w.OpenKey(w.HKEY_CURRENT_USER,path) as k:
                    empty = w.QueryInfoKey(k)[:2] == (0,0)
                if empty:
                    w.DeleteKey(w.HKEY_CURRENT_USER,path)
            except FileNotFoundError:
                pass
    ctypes.windll.shell32.SHChangeNotify(0x08000000,0,None,None)


def classify(fps, samples):
    rate = next((r for r in (F(24),F(24000,1001)) if abs(fps-r)<0.001), None)
    if not rate or len(samples)<4:
        return None, 'unconfirmed film rate'
    start = samples[0][0]
    for i,(stamp,fmt,w,h,interlaced,matrix,transfer,primaries,rng) in enumerate(samples):
        if fmt != 'yuv420p' or interlaced or w%2 or h%2:
            return None,'requires progressive 8-bit 4:2:0'
        if matrix not in (1,2) or transfer not in (1,2,6) or primaries not in (1,2) or rng not in (0,1):
            return None,'color format outside SDR Rec.709 profile'
        if matrix == 2 and h<720 and w<1280:
            return None,'unknown SD color matrix'
        if abs(stamp-start-F(i)/rate) > F(2,1000):
            return None,'irregular timestamps'
    return str(rate),''


def inspect_movie(path):
    import av
    with av.open(str(path)) as container:
        if len(container.streams.video) != 1:
            return None,'multiple or missing video streams'
        stream = container.streams.video[0]
        ctx = stream.codec_context
        frames = []
        for frame in container.decode(stream):
            if frame.pts is None:
                break
            frames.append((frame.pts*frame.time_base,frame.format.name,frame.width,frame.height,
                           frame.interlaced_frame,int(frame.colorspace),
                           int(getattr(frame,'color_trc',ctx.color_trc)),
                           int(getattr(frame,'color_primaries',ctx.color_primaries)),
                           int(frame.color_range)))
            if len(frames)==24:
                break
        return classify(stream.average_rate or 0,frames)


def command(cfg,path,rate,reason='',proof=None):
    env = os.environ.copy()
    for k in ('VFG_SOURCE','VFG_MODE','VFG_TARGET','VFG_PROOF'):
        env.pop(k,None)
    args = [cfg['mpv'],'--no-config','--load-scripts=no','--interpolation=no','--video-sync=audio']
    if rate:
        site = ROOT/'.venv'/'Lib'/'site-packages'
        env.update(VFG_MODE=cfg['quality'],VFG_TARGET=str(cfg['target']),VFG_SOURCE=rate,
                   VSSCRIPT_PATH=cfg['dll'],PYTHONPATH=str(site),PYTHONNOUSERSITE='1',
                   PATH=os.pathsep.join([str(Path(cfg['dll']).parent),str(Path(sys.base_prefix)),
                                         str(ROOT/'.venv'/'Scripts'),env.get('PATH','')]))
        args.extend(['--hwdec=no','--vf='+VF])
        label = 'Maxine target %g fps | %s' % (float(F(rate))*cfg['target']/24,cfg['quality'])
    else:
        label = 'Original fps | '+reason
    if proof:
        env['VFG_PROOF']=str(proof)
        args.extend(['--terminal=yes','--vo=null','--audio=no','--frames=8','--untimed'])
    else:
        args.extend(['--osd-playing-msg='+label,'--osd-playing-msg-duration=3000'])
    return args+['--',str(path)],env


def execute(cfg,path,rate,reason='',proof=None,log=None):
    args,env = command(cfg,path,rate,reason,proof)
    return subprocess.run(args,cwd=ROOT,env=env,stdin=subprocess.DEVNULL,
                          stdout=log or subprocess.DEVNULL,stderr=subprocess.STDOUT,
                          creationflags=subprocess.CREATE_NO_WINDOW,
                          timeout=240 if proof else None).returncode


def smoke(cfg):
    with tempfile.TemporaryDirectory() as tmp:
        clip = Path(tmp)/'sample.y4m'
        proof = Path(tmp)/'generated.txt'
        with clip.open('wb') as f:
            f.write(b'YUV4MPEG2 W1280 H720 F24:1 Ip A1:1 C420jpeg\n')
            for n in range(32):
                row = bytes([40])*(100+n*8)+bytes([200])*140+bytes([40])*(1040-n*8)
                f.write(b'FRAME\n'+row*720+bytes([128])*(1280*360))
        with (ROOT/'setup.log').open('wb') as log:
            code = execute(cfg,clip,'24',proof=proof,log=log)
        if code or not proof.exists():
            raise RuntimeError('mpv did not confirm a generated frame. See setup.log. Check mpv VapourSynth support, the driver and Python installation.')


def preferences(setup):
    import tkinter as tk
    from tkinter import filedialog,ttk,messagebox
    import shutil
    cfg = json.loads(PREF.read_text('utf8')) if PREF.exists() else {}
    if setup:
        found = list((ROOT/'.venv'/'Lib'/'site-packages').rglob('vsscript.dll'))
        if not found:
            raise RuntimeError('VSScript.dll missing in the virtual environment. Check the VapourSynth wheel.')
        cfg['dll']=str(found[0])
        mpv = ROOT/'mpv'/'mpv.exe'
        candidate = cfg.get('mpv') or (str(mpv) if mpv.exists() else shutil.which('mpv.exe'))
        if not candidate:
            candidate = filedialog.askopenfilename(title='Choose the 64-bit mpv.exe',filetypes=[('mpv','mpv.exe')])
        if not candidate:
            raise RuntimeError('No mpv executable selected.')
        cfg['mpv']=str(Path(candidate).resolve())
    root=tk.Tk()
    root.title(APP)
    root.resizable(False,False)
    panel=ttk.Frame(root,padding=22)
    panel.pack()
    ttk.Label(panel,text='Movie playback',font=('Segoe UI',15,'bold')).pack(anchor='w')
    choices=[]
    for title,options,key in [('Target frame rate',['60','120'],'target'),('Model',['MEDIUM','LOW','HIGH'],'quality')]:
        ttk.Label(panel,text=title).pack(anchor='w',pady=(12,3))
        box=ttk.Combobox(panel,state='readonly',values=options,width=34)
        box.set(str(cfg.get(key,options[0])))
        box.pack()
        choices.append(box)
    ttk.Label(panel,text='Other formats play at their original rate.').pack(pady=14)
    accepted=[]
    def save():
        cfg.update(target=int(choices[0].get()),quality=choices[1].get())
        accepted.append(True)
        root.destroy()
    ttk.Button(panel,text='Test and register' if setup else 'Save',command=save).pack(fill='x')
    root.mainloop()
    if not accepted:
        return
    if setup:
        print('Testing a 720p clip through mpv and Maxine. Please wait...',flush=True)
        smoke(cfg)
    PREF.write_text(json.dumps(cfg,indent=2),'utf8')
    if setup:
        registry()
        messagebox.showinfo(APP,'Generated a test frame. Choose VFG Player for .mkv and .mp4 in Windows Default apps. You can also use Open with > Always.')
        os.startfile('ms-settings:defaultapps?registeredAppUser=VFG%20Player')


def play(path):
    cfg=json.loads(PREF.read_text('utf8'))
    if path.suffix.lower() not in EXT:
        rate,reason=None,'other file type'
    else:
        try:
            rate,reason=inspect_movie(path)
        except Exception as exc:
            rate,reason=None,'probe unavailable ('+type(exc).__name__+')'
    code=execute(cfg,path,rate,reason)
    if code and rate:
        from tkinter import messagebox
        if messagebox.askyesno(APP,'mpv exited with an error. Retry from the beginning without interpolation?'):
            code=execute(cfg,path,None,'retry')
        else:
            return
    if code:
        raise RuntimeError('mpv could not play this file. Exit code '+str(code))


if __name__=='__main__':
    try:
        action=sys.argv[1]
        if action=='play':
            play(Path(sys.argv[2]))
        elif action=='remove':
            registry(True)
            print('Registration removed. You may now delete the player folder.')
        elif action in ('settings','setup'):
            preferences(action=='setup')
    except Exception as exc:
        if sys.stderr:
            import traceback
            traceback.print_exc()
        ctypes.windll.user32.MessageBoxW(None,str(exc),APP,16)
        sys.exit(1)
