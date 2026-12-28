"""Windows part of the control audit: real mouse, real keyboard, on a Windows machine in the cloud.
Test tones only. The app under test is the repo's own code plus hook/listen.patch (reads state out)."""
import ctypes,ctypes.wintypes as W,json,math,os,re,struct,subprocess,sys,threading,time,wave,glob,shutil,http.server
from PIL import ImageGrab
HERE=os.path.dirname(os.path.abspath(__file__))+os.sep; ROOT=os.getcwd()+os.sep; OUT=ROOT+'out'+os.sep; os.makedirs(OUT,exist_ok=True); T=ROOT+'w'+os.sep; os.makedirs(T,exist_ok=True)
U=ctypes.windll.user32; RES={}
PARR={p['id']:p for p in json.load(open(HERE+'params.json'))}
def o(i,ok,ev): RES[i]=['PASS' if ok is True else 'FAIL' if ok is False else ok,ev]; print(RES[i][0],i,ev,flush=True)
class DM(ctypes.Structure): _fields_=[('dmDeviceName',ctypes.c_wchar*32),('dmSpecVersion',W.WORD),('dmDriverVersion',W.WORD),('dmSize',W.WORD),('dmDriverExtra',W.WORD),('dmFields',W.DWORD),('u',ctypes.c_byte*16),('dmColor',ctypes.c_short),('dmDuplex',ctypes.c_short),('dmYRes',ctypes.c_short),('dmTT',ctypes.c_short),('dmCollate',ctypes.c_short),('dmFormName',ctypes.c_wchar*32),('dmLogPixels',W.WORD),('dmBits',W.DWORD),('dmW',W.DWORD),('dmH',W.DWORD),('dmFlags',W.DWORD),('dmFreq',W.DWORD),('x',W.DWORD*8)]
def bigscreen():
    m=DM(); m.dmSize=ctypes.sizeof(DM); i=0; best=None
    while U.EnumDisplaySettingsW(None,i,ctypes.byref(m)):
        i+=1
        if m.dmW>=1600 and m.dmH>=900 and (best is None or m.dmW*m.dmH<best[0]*best[1]): best=(m.dmW,m.dmH)
    if best: m.dmW,m.dmH=best; m.dmFields=0x180000; print('screen',best,U.ChangeDisplaySettingsW(ctypes.byref(m),0))
    print('screen is',U.GetSystemMetrics(0),U.GetSystemMetrics(1))
VK=dict(ctrl=0x11,shift=0x10,alt=0x12,space=0x20,Escape=0x1B,Return=0x0D,BackSpace=8,F1=0x70,Tab=9)
def fg():
    b=ctypes.create_unicode_buffer(300); U.GetWindowTextW(U.GetForegroundWindow(),b,300); return b.value
def titles():
    r=[]
    @ctypes.WINFUNCTYPE(W.BOOL,W.HWND,W.LPARAM)
    def f(h,l):
        if U.IsWindowVisible(h):
            b=ctypes.create_unicode_buffer(300); U.GetWindowTextW(h,b,300); b.value and r.append(b.value)
        return True
    U.EnumWindows(f,0); return r
class App:
    n=0
    def __init__(s,args=()):
        App.n+=1; s.dir=OUT; s.ctl=T+f'c{App.n}'; s.top=None; s.jumps=[]; exe=glob.glob(ROOT+'app/**/Hybrid Studio 2.0.exe',recursive=True)[0]
        s.p=subprocess.Popen([exe,*args],env={**os.environ,'HEM_FAKE_AUDIO':'1','HEM_NOGL':'1','HEM_CTL':s.ctl}); e=time.time()+25
        while True:
            try: s.cmd('page 0',3); break
            except RuntimeError:
                if time.time()>e or not s.alive(): raise
        time.sleep(1)
    def alive(s): return s.p.poll() is None
    def cmd(s,c,t=10):
        out=s.ctl+'.out'
        try: os.remove(out)
        except OSError: pass
        if not s.alive(): raise RuntimeError('APP GONE exit %s '%s.p.returncode+(open(s.ctl+'.crash').read()[:3000] if os.path.exists(s.ctl+'.crash') else ''))
        open(s.ctl+'.t','w').write(c); os.replace(s.ctl+'.t',s.ctl+'.in'); e=time.time()+t
        while time.time()<e:
            if os.path.exists(out):
                try: r=open(out).read(); return r[3:]
                except OSError: pass
            if not s.alive(): raise RuntimeError('APP GONE exit %s after %s '%(s.p.returncode,c))
            time.sleep(.004)
        raise RuntimeError('APP FROZEN on '+c)
    def dump(s): s.cmd(f'dump {T}d.json'); return json.load(open(T+'d.json',encoding='utf8'))
    def params(s): s.cmd(f'params {T}p.txt'); return {a:float(b) for a,b in (l.split() for l in open(T+'p.txt') if l.strip())}
    def state(s): s.cmd(f'state {T}s.xml'); return open(T+'s.xml',encoding='utf8').read()
    def status(s): return s.cmd('status')
    def x(s,*a):
        a=list(a)
        while a:
            q=a.pop(0)
            if q=='mousemove': U.SetCursorPos(int(a.pop(0)),int(a.pop(0))); U.mouse_event(1,0,0,0,0)
            elif q=='sleep': time.sleep(float(a.pop(0)))
            elif q=='mousedown': U.mouse_event(2 if a.pop(0)==1 else 8,0,0,0,0)
            elif q=='mouseup': U.mouse_event(4 if a.pop(0)==1 else 16,0,0,0,0)
    def click(s,x,y,b=1,n=1,wait=.08):
        s.x('mousemove',x,y,'sleep',.03)
        for i in range(n): s.x('mousedown',b,'sleep',.03,'mouseup',b,'sleep',.03)
        time.sleep(wait)
    def drag(s,x,y,dx,dy,b=1,steps=4,wait=.06):
        s.x('mousemove',x,y,'sleep',.03,'mousedown',b,'sleep',.03)
        for i in range(1,steps+1): s.x('mousemove',x+dx*i/steps,y+dy*i/steps,'sleep',.02)
        s.x('mouseup',b); time.sleep(wait)
    def key(s,*ks,wait=.15):
        for k in ks:
            v=[VK.get(q) or ord(q.upper()) for q in k.split('+')]
            for q in v: U.keybd_event(q,U.MapVirtualKeyW(q,0),0,0); time.sleep(.02)
            for q in v[::-1]: U.keybd_event(q,U.MapVirtualKeyW(q,0),2,0); time.sleep(.01)
        time.sleep(wait)
    def type(s,t,wait=.2):
        for ch in t:
            v=U.VkKeyScanW(ord(ch)); sh=v>>8&1; v&=255
            if sh: U.keybd_event(0x10,0x2A,0,0)
            U.keybd_event(v,U.MapVirtualKeyW(v,0),0,0); U.keybd_event(v,U.MapVirtualKeyW(v,0),2,0)
            if sh: U.keybd_event(0x10,0x2A,2,0)
            time.sleep(.006)
        time.sleep(wait)
    def shot(s,f): 
        try: ImageGrab.grab().save(f if os.sep in f else OUT+f)
        except Exception as e: print('no picture',e)
    def items(s): return [c for c in s.dump() if 'ItemComponent' in c['type'] and c.get('title')]
    def find(s,**k): return [c for c in s.dump() if all(k[q] in str(c.get(q,'')) for q in k)]
    def btn(s,text,wait=.2):
        b=[c for c in s.dump() if c.get('text')==text and 'Button' in c['type']] or [c for c in s.dump() if c.get('text')==text]
        if not b: return False
        c=b[-1]; s.click(c['x']+c['w']/2,c['y']+c['h']/2,wait=wait); return True
    def wins(s): return [c for c in s.dump() if c['depth']==0 and 'Tooltip' not in c['type']]
    def raise_(s): pass
    def kill(s):
        if s.alive(): s.p.kill()
        s.p.wait(8)
def awaitp(a,p0,t=1.5):
    e=time.time()+t
    while time.time()<e:
        q=a.params(); ch={k:(p0[k],q[k]) for k in q if p0[k]!=q[k]}
        if ch: time.sleep(.05); q=a.params(); return {k:(p0[k],q[k]) for k in q if p0[k]!=q[k]},q
        time.sleep(.04)
    return {},p0
def wait_items(a,t=2):
    e=time.time()+t
    while time.time()<e:
        i=a.items()
        if i: return i
        time.sleep(.05)
    return []
def no_items(a,t=1):
    e=time.time()+t
    while time.time()<e and a.items(): time.sleep(.04)
def topclick(a,c,fx=.5,fy=.5,b=1): a.click(c['x']+c['w']*fx,c['y']+c['h']*fy,b=b,wait=.02)
def pickitem(a,z,tries=5):
    for i in range(tries):
        x=int(z['x']+30+i*3); y=int(z['y']+z['h']/2)
        a.x('mousemove',x,y,'sleep','.03','mousemove',x+3,y+1,'sleep','.1','mousedown',1,'sleep','.04','mouseup',1); e=time.time()+.35
        while time.time()<e:
            if not a.items(): return True
            time.sleep(.03)
    return False
def ensure(a,ctx,rec=None):
    if not getattr(a,'top',None): return
    w=[c for c in a.dump() if c['depth']==0 and 'Tooltip' not in c['type'] and 'Menu' not in c['type'] and 'BubbleMessage' not in c['type'] and 'PopupDisplay' not in c['type']]
    if w and a.top not in w[-1]['type'] and any(a.top in x['type'] for x in w):
        a.jumps.append(ctx); a.raise_(); time.sleep(.25)
def sweep(a,ctrls,defaults,rec,extra_ok=(),learn=True,idkey=lambda c:c['param']):
    """real mouse on every control: move it, right-click Reset, right-click MIDI Learn + a hardware CC"""
    cc=20
    for c in ctrls:
        ensure(a,'start '+c['param'])
        occ=[x for x in ctrls if x['param']==c['param']].index(c); now=[x for x in a.dump() if x.get('param')==c['param']]
        if occ<len(now): c={**c,**{q:now[occ][q] for q in 'xywh'}}
        pid=c['param']; k=idkey(c); t=c['type']; r=dict(param=pid); p=a.params(); ch={}
        try:
            for att in range(2):
                if 'Slider' in t or 'Knob' in t or 'Fader' in t:
                    q=PARR[pid]; up=(p[pid]-q['min'])/(q['max']-q['min'])<.6; horiz=c['w']>c['h']*2.2; vert=c['h']>c['w']*1.8
                    cy=c['y']+c['h']*(.42 if c['h']>30 else .5)
                    if horiz: f=(p[pid]-q['min'])/(q['max']-q['min']); a.drag(c['x']+c['w']*.3,cy,c['w']*.4,0,wait=.02); 
                    else: a.drag(c['x']+c['w']*.5,cy,0,-40 if up else 40,wait=.02)
                elif 'Combo' in t:
                    topclick(a,c); it=wait_items(a); it=[i for i in it if not i.get('disabled') and i.get('title')]
                    if len(it)>1:
                        cur=a.params()[pid]; w=[i for i in it if i['title']!=c.get('text')]; pickitem(a,w[min(len(w)-1,1)])
                else: topclick(a,c)
                ch,n=awaitp(a,p)
                if ch: break
            r['move']=ch
            if not ch: a.shot(OUT+'nomove_'+pid+'.png')
            ensure(a,'after moving '+pid)
            topclick(a,c,.5,.42 if c['h']>30 else .5,b=3); it=wait_items(a) or (a.key('Escape'),time.sleep(.3),topclick(a,c,.5,.42 if c['h']>30 else .5,b=3),wait_items(a))[-1]; r['menu']=[i['title'] for i in it]; z=[i for i in it if 'Reset to Default' in i['title']]
            if z: q0=a.params(); pickitem(a,z[0]); time.sleep(.05); awaitp(a,q0,.5); r['reset']=[a.params()[pid],defaults.get(pid)]
            ensure(a,'after right-click Reset '+pid)
            if learn:
                topclick(a,c,.5,.42 if c['h']>30 else .5,b=3); it=wait_items(a) or (a.key('Escape'),time.sleep(.3),topclick(a,c,.5,.42 if c['h']>30 else .5,b=3),wait_items(a))[-1]; z=[i for i in it if 'MIDI Learn' in i['title']]
                if z:
                    pickitem(a,z[0]); time.sleep(.08); q0=a.params(); a.cmd(f'midi 176 {cc} 127'); time.sleep(.05); a.cmd(f'midi 176 {cc} 100'); c2,_=awaitp(a,q0,.8); a.cmd(f'midi 176 {cc} 3'); c3,_=awaitp(a,q0,.6); r['learn']=pid in c2 or pid in c3; r['learnch']={**c2,**c3}; ensure(a,'after right-click MIDI Learn '+pid)
                    topclick(a,c,.5,.42 if c['h']>30 else .5,b=3); it=wait_items(a) or (a.key('Escape'),time.sleep(.3),topclick(a,c,.5,.42 if c['h']>30 else .5,b=3),wait_items(a))[-1]; r['menu2']=[i['title'] for i in it]; z=[i for i in it if 'Clear MIDI Mapping' in i['title'] and not i.get('disabled')]
                    if z: pickitem(a,z[0]); time.sleep(.05); q0=a.params(); a.cmd(f'midi 176 {cc} 64'); time.sleep(.12); r['cleared']=a.params()==q0
                    else: a.key('Escape')
        except RuntimeError as e: r['error']=str(e); rec[k]=r; raise
        for x,(b4,_) in {**r.get('move',{})}.items(): 
            if x!=pid: a.cmd(f'set {x} {b4}')
        if a.items(): a.key('Escape')
        rec[k]=r
def run(a,job,rec):
    a.top=None; a.jumps=getattr(a,'jumps',[])
    kind,_,arg=job.partition(':')
    if kind in('page','sfx','bf'): a.cmd('closemods'); time.sleep(.2)
    if kind=='page': a.cmd(f'page {arg.split(",")[0]}'); time.sleep(.5); f=arg.split(',',1)[1]; cs=[c for c in a.dump() if c.get('param') and re.search(f,c['param'])]; groups=[('',cs)]
    if kind=='plate':
        arg,_,pf=arg.partition('/'); m=int(arg); a.cmd('closemods'); time.sleep(.2); a.cmd(f'module {m}'); time.sleep(1.1); a.top='ModuleWindow'; a.raise_=lambda m=m:a.cmd(f'module {m}'); cs=[c for c in a.dump() if c.get('param','').startswith(f'm{m:02d}_') and re.search(pf,c['param'])]; groups=[('',cs)]
        if m==3:
            groups[0]=('',cs)
    if kind=='bf':
        a.cmd('page 6'); time.sleep(.5); t=arg; b=[c for c in a.dump() if c.get('text','').upper()==t.upper() and 'Button' in c['type'] and not c.get('param')]; topclick(a,b[0]); time.sleep(.5); cs=[c for c in a.dump() if c.get('param','').startswith(f'bf_{t.lower()}_')]; groups=[('',cs)]
    if kind=='sfx':
        L=int(arg); a.cmd('page 5'); time.sleep(.4); 
        if not a.find(type='SunoFixWindow'): a.btn('OPEN SUNO FIX'); time.sleep(.8)
        a.top='SunoFixWindow'; a.raise_=lambda:a.btn('OPEN SUNO FIX'); a.cmd(f'set sfx_lane {L}'); time.sleep(.15); a.cmd(f'set sfx_lane {L}'); time.sleep(.3); cs=[c for c in a.dump() if c.get('param','').startswith(f'sfx{L-1}_')]+([c for c in a.dump() if c.get('param','') in('sfx_compare','sfx_listen','sfx_capture','sfx_lanelock')] if L==1 else []); groups=[('',cs)]
    cs=groups[0][1]; cnt={}
    for c in cs: cnt[c['param']]=cnt.get(c['param'],0)+1
    seen={}; one=[]
    for c in cs:
        p=c['param']; n=seen.get(p,0); seen[p]=n+1; c['_k']=f'{p}#{n}' if cnt[p]>1 else p
        if cnt[p]>1 and 'Button' in c['type']:   # radio: first point the group somewhere else, click this one
            q=PARR[p]; r={}; 
            for v in range(int(q['min']),int(q['max'])+1):
                a.cmd(f'set {p} {v}'); time.sleep(.06); p0=a.params(); topclick(a,c); ch,_=awaitp(a,p0,.5)
                if p in ch: r=ch; break
            rec[job+'|'+c['_k']]=dict(param=p,move=r,radio=True); one.append(c) if n==0 else None
        else: one.append(c)
    r2={}; radios={c['param'] for c in one if '#' in c['_k']}
    try: sweep(a,one,D,r2,idkey=lambda c:c['_k'])
    finally:
        for k,v in r2.items():
            kk=job+'|'+k
            if '#' in k: v['move']=rec[kk]['move'] or v.get('move')
            rec[kk]=v
    if kind=='plate' and arg=='3' and pf in('','bands'):   # band knobs re-point to the selected band
        for b in range(2,9):
            a.cmd(f'set m03_selected {b-1}'); time.sleep(.3); cs=[c for c in a.dump() if re.match(rf'm03_b{b}_(att|dyn|mode|range|rel|thr)$',c.get('param',''))]; r2={}
            for c in cs: c['_k']=c['param']
            try: sweep(a,cs,D,r2,learn=False,idkey=lambda c:c['_k'])
            finally: [rec.__setitem__(job+'|'+k,v) for k,v in r2.items()]

def tone(f,hz,sec=10,amp=.3):
    w=wave.open(f,'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); n=int(sec*48000); w.writeframes(b''.join(struct.pack('<hh',*(2*[int(32767*amp*math.sin(2*math.pi*hz*i/48000))])) for i in range(n))); w.close()
def readwav(f):
    b=open(f,'rb').read(); i=12
    while b[i:i+4]!=b'fmt ': i+=8+struct.unpack('<I',b[i+4:i+8])[0]
    fm=struct.unpack('<HHIIHH',b[i+8:i+24]); j=b.index(b'data',i); return dict(tag=fm[0],ch=fm[1],rate=fm[2],bits=fm[5],secs=struct.unpack('<I',b[j+4:j+8])[0]/fm[4]/1.0/fm[2])
def native(path,wait=1.2):
    """a real Windows file window: wait for it, type the path, Enter"""
    e=time.time()+8
    while time.time()<e and 'Hybrid Studio 2.0' in fg() or not fg():
        time.sleep(.1)
        if time.time()>e: break
    t=fg(); time.sleep(.8); a.shot('native_%d.png'%int(time.time())); a.key('alt+n'); a.key('ctrl+a'); a.type(path); a.key('Return'); time.sleep(wait); return t
hz=lambda t:[c for c in a.dump() if c.get('text')==t and 'HitZone' in c['type']][0]
def menu(m,*path):
    topclick(a,hz(m)); it=wait_items(a)
    for i,p in enumerate(path):
        z=[x for x in it if x['title']==p or x['title'].startswith(p+' ')] or [x for x in it if x['title'].startswith(p)]
        if not z: a.key('Escape'); return False
        if i<len(path)-1: a.x('mousemove',z[0]['x']+30,z[0]['y']+8,'sleep',.05,'mousemove',z[0]['x']+40,z[0]['y']+9); time.sleep(.6); it=a.items()
        else: return pickitem(a,z[-1])
def button(t): r=a.btn(t,.5); return r
def tabs(): return [c['text'] for c in a.dump() if c.get('on') and c.get('text') in('MIXER','SEQUENCER','MASTER','ANALYZER','RACK','SUNO FIX','BEAT FORGE','SONG FORGE')]
play=lambda:a.params()['transport_play']
def shell():
    global a
    a=App(); a.shot('start.png'); p=play(); a.key('space',wait=.4); o('win.space_at_start',play()!=p,'Space right after the app opens, before any click'); a.click(*[(c['x']+c['w']-20,c['y']+8) for c in a.dump() if c.get('text')=='SONG FORGE'][0]); a.cmd('page 0'); a.cmd('set transport_play 0')
    p=play(); a.key('space',wait=.4); q=play(); a.key('space',wait=.4); o('key.space',p!=q and play()==p,'plays, then stops')
    names=['MIXER','SEQUENCER','MASTER','ANALYZER','RACK','SUNO FIX','BEAT FORGE','SONG FORGE']
    for i,n in enumerate(names): a.cmd(f'page {(i+3)%8}'); a.key(str(i+1),wait=.4); o(f'key.{i+1}',tabs()==[n],'goes to '+n)
    a.cmd('page 0'); a.key('ctrl+e',wait=1); w=[c for c in a.dump() if 'Button' in c['type'] and c.get('text')=='Export']; a.shot('export.png'); o('key.e',bool(w),'opens the Export window'); a.key('Escape',wait=.5)
    a.cmd('set lane0_gain -5'); a.cmd('page 1'); time.sleep(.4); g=[c for c in a.dump() if 'SequencerGrid' in c['type']][0]; a.click(g['x']+g['w']*.5,g['y']+60); a.key('ctrl+n',wait=1); w=[c.get('text') for c in a.dump() if c.get('text') in ("Save","Don't Save","Cancel")]; a.shot('newq.png'); o('key.n',{"Save","Don't Save","Cancel"}<=set(w),'unsaved work: asks Save / Don\'t Save / Cancel, then starts a new project'); button("Don't Save"); time.sleep(.8); o('file.new',a.params()['lane0_gain']==0,'OK clears it: '+a.status())
    f=T+'win test.hemproj'; a.key('ctrl+s'); t=native(f); o('key.s',os.path.exists(f),f'first save opens the Windows save window "{t}"; file written'); os.path.exists(f) and os.remove(f); f2=T+'win test 2.hemproj'; a.key('ctrl+shift+s'); t=native(f2); o('key.ss',os.path.exists(f2),f'window "{t}"; file written')
    m=os.path.getmtime(f2) if os.path.exists(f2) else 0; time.sleep(1.1); a.key('ctrl+s',wait=1); o('file.save',os.path.exists(f2) and os.path.getmtime(f2)>m,'saves over the open project, no question')
    tone(T+'tone a.wav',220); a.key('ctrl+o'); t=native(T+'tone a.wav',2); o('key.o','tone a' in a.cmd('lanes'),f'window "{t}"; the file lands in lane 1: '+a.status())
    a.cmd('page 1'); time.sleep(.5); g=[c for c in a.dump() if 'SequencerGrid' in c['type']][0]; [a.click(g['x']+g['w']*(.146+.0267*q),g['y']+g['h']*(l+.5)/13) for l in (0,1) for q in (0,4,8,12)]; time.sleep(.3); a.shot('sequencer-stem-lane1-seq-lane2.png'); a.cmd('page 0')
    n0=len(titles()); a.key('F1',wait=5); o('key.f1','opened' in a.status(),a.status()+' | windows now: '+str([t for t in titles() if t not in ('Program Manager','')][:8])); a.shot('f1.png'); subprocess.run('taskkill /F /IM msedge.exe /IM chrome.exe /IM iexplore.exe /IM firefox.exe',shell=True,capture_output=True); time.sleep(1)
    a.cmd('module 3'); time.sleep(1.2); a.shot('plate.png'); p=play(); a.key('space',wait=.4); r=play()!=p; o('win.space_in_plugin',r,'Space with a plugin window in front (front window: '+fg()+')'); a.cmd('closemods'); time.sleep(.5); p=play(); a.key('space',wait=.4); o('win.space_after_plugin',play()!=p,'Space after the plugin window closes'); a.cmd('set transport_play 0')
    w0=a.wins()[0]; topclick(a,hz('max')); time.sleep(1); w1=a.wins()[0]; a.shot('max.png'); topclick(a,hz('max')); time.sleep(1); w2=a.wins()[0]; s=lambda w:(w['x'],w['y'],w['w'],w['h']); o('win.max',s(w1)!=s(w0) and s(w2)==s(w0),f'{s(w0)} -> {s(w1)} -> {s(w2)}')
    z=[c for c in a.dump() if 'DragZone' in c['type']][0]; mid=lambda z:(z['x']+z['w']*.2,z['y']+z['h']*.5); a.click(*mid(z),n=2,wait=1); w1=a.wins()[0]; z=[c for c in a.dump() if 'DragZone' in c['type']][0]; a.click(*mid(z),n=2,wait=1); w2=a.wins()[0]; o('win.title',s(w1)!=s(w0) and s(w2)==s(w0),f'double-click {s(w0)} -> {s(w1)} -> {s(w2)}')
    z=[c for c in a.dump() if 'DragZone' in c['type']][0]; a.drag(*mid(z),30,20,wait=.5); w3=a.wins()[0]; o('win.title_drag',(w3['x']-w2['x'],w3['y']-w2['y'])==(30,20),'dragging the title moves the window')
    menu('studio','Maximise'); time.sleep(.8); w4=a.wins()[0]; menu('studio','Maximise'); time.sleep(.8); w5=a.wins()[0]; o('studio.max',s(w4)!=s(w3) and s(w5)==s(w3),f'{s(w3)} -> {s(w4)} -> {s(w5)}')
    h=U.FindWindowW(None,[t for t in titles() if t.startswith('Hybrid Studio')][0]); topclick(a,hz('min')); time.sleep(.8); m=bool(U.IsIconic(h)); U.ShowWindow(h,9); time.sleep(.8); o('win.min',m and not U.IsIconic(h),'goes to the taskbar and comes back')
    menu('file','Audio / MIDI'); time.sleep(1); a.shot('audio.png'); o('win.audiowindow',len(a.wins())==2,str([c.get('text') for c in a.dump() if c.get('text') and c['depth']<9 and c['x']>300][-22:])); a.key('Escape',wait=.5)
    # closing with unsaved work
    a.cmd('page 0'); a.cmd('set lane0_gain -11'); time.sleep(.3); print('before close',titles()[:6],a.wins()); a.shot('close0.png'); topclick(a,hz('close')); t0=time.time()
    while a.alive() and time.time()-t0<8: time.sleep(.1)
    print('close took',round(time.time()-t0,1),'exit',a.p.poll(),titles()[:8]); a.shot('close1.png'); alive=a.alive(); o('win.close_unsaved','FAIL' if not alive else 'PASS','closing with unsaved changes: '+('app closes at once, no question, the change is lost' if not alive else 'app asks first'))
    if alive: z=[c for c in a.dump() if c.get('text')=="Don't Save"]; topclick(a,z[-1]) if z else None; time.sleep(2); o('win.close_dontsave',bool(z) and not a.alive(),"Don't Save then closes the app")
    a.kill()
    a=App(); o('win.reopens_last',f2 in a.cmd('file'),'next start opens the last project by itself: '+a.cmd('file')+' | fader '+str(a.params()['lane0_gain'])); menu('file','Quit'); time.sleep(1.5); o('file.quit',not a.alive(),'closes the app'); a.kill()
def files():
    global a
    a=App()
    for i in range(1,14): f=T+f'tone {i:02d}.wav'; tone(f,110+20*i,9); menu('file','Import Audio to Lane',f'Lane {i}'); t=native(f,1.2); o(f'file.import{i}',os.path.basename(f) in a.cmd('lanes').split('|')[i-1],f'window "{t}", lands in lane {i}')
    topclick(a,[c for c in a.dump() if c.get('text')=='EXPORT'][-1]); time.sleep(.8); a.shot('exp1.png'); f=T+'win export.wav'; button('Export'); t=native(f,1); e=time.time()+60
    while time.time()<e and 'xport' not in a.status(): time.sleep(.3)
    time.sleep(2); ok=os.path.exists(f); o('dlg.ExportWAV.Export',ok,f'window "{t}"; {readwav(f) if ok else ""}; {a.status()}'); a.shot('exp2.png')
    a.cmd('page 5'); time.sleep(.4); button('EXPORT ALL'); time.sleep(.5); a.shot('expall.png'); button('Export'); d=T+'stems'; os.makedirs(d,exist_ok=True); t=native(d,1.5); a.shot('expall2.png')
    if 'Hybrid' not in fg(): a.key('Return',wait=1.5)
    time.sleep(12); l=[x for r,_,fs in os.walk(d) for x in fs]; a.shot('expall3.png'); o('dlg.ExportAll.Export',len(l)==14,f'window "{t}"; files {sorted(l)}; {a.status()}')
    # drop: through the app's own window handler (a real Explorer drag cannot be scripted safely)
    a.cmd('module 2'); time.sleep(1); a.shot('p2.png'); a.kill()
def lanes13():
    """SUNO FIX plate: do the knobs follow the lane that was clicked?"""
    global a
    fs=[]
    for i in range(1,14): f=T+f'tone {i:02d}.wav'; tone(f,110+20*i,9); fs.append(f)
    a=App(); a.cmd('drop _ 700 400 '+' '.join('"%s"'%f for f in fs)); time.sleep(2.5); a.cmd('page 5'); time.sleep(.4); button('OPEN SUNO FIX'); time.sleep(1.5)
    st=[c for c in a.dump() if 'LaneStrip' in c['type']][0]; li=[c for c in a.dump() if 'AnalysisList' in c['type']][0]
    bound=lambda:int(sorted({re.match(r'sfx(\d+)_',c['param']).group(1) for c in a.dump() if re.match(r'sfx\d+_',c.get('param',''))},key=int)[0])+1; sel=lambda:int(float(a.cmd('get sfx_lane')))
    for nm,xy in (('btn',lambda i:(st['x']+st['w']*(i+.5)/13,st['y']+st['h']/2)),('list',lambda i:(li['x']+250,li['y']+li['h']*(.115+.87*(i+.5)/13)))):
        for i in list(range(1,13))+[0]:
            a.click(*xy(i),wait=.4); s1,b1=sel(),bound(); a.click(*xy(i),wait=.4); b2=bound(); o(f'sfp{i}.{nm}',s1==b1==i+1,f'lane {s1} selected, knobs on lane {b1}; after a second click lane {b2}')
    a.shot('lanes.png')
    menu('file','Audio / MIDI'); time.sleep(1); cb=[c for c in a.dump() if 'ComboBox' in c['type'] and not c.get('param') and c['depth']<9]; w=a.wins()[-1]; print(w,[(c.get('name'),c.get('text'),c['x'],c['y']) for c in cb]); cb=[c for c in cb if 'Sound' in str(c.get('text')) or 'Audio' in str(c.get('text'))]
    if cb:
        t0=cb[0]['text']; topclick(a,cb[0]); it=wait_items(a); ts=[i['title'] for i in it]; z=[i for i in it if i['title']!=t0]; pickitem(a,z[0]); time.sleep(1.5); t1=[c.get('text') for c in a.dump() if 'ComboBox' in c['type'] and c['x']==cb[0]['x'] and c['y']==cb[0]['y']]; a.shot('audio2.png'); o('dlg.AudioMIDISettings.Device type',t1 and t1[0]!=t0,f'choices {ts}; {t0} -> {t1}')
    a.kill()
def song():
    global a
    d=T+'ACE stand-in'; os.makedirs(d,exist_ok=True); open(d+'/start_api_server.bat','w').write('@echo off\r\necho stand-in > started.txt\r\n"%s" "%sfake_ace.py" 8123 "%s" 4\r\n'%(sys.executable,HERE,T+'ace.log')); a=App(); a.cmd('page 7'); time.sleep(.5); button('SET UP'); a.shot('sf.png')
    e=[c for c in a.dump() if c.get('name')=='folder' and 'TextEditor' in c['type']][0]; a.click(e['x']+60,e['y']+e['h']/2); a.key('ctrl+a'); a.type(d); e=[c for c in a.dump() if c.get('name')=='server' and 'TextEditor' in c['type']][0]; a.click(e['x']+60,e['y']+e['h']/2); a.key('ctrl+a'); a.type('127.0.0.1:8123'); button('SAVE'); print(a.status()); button('START ENGINE'); has=lambda s:[c['text'] for c in a.dump() if s in str(c.get('text',''))]; e=time.time()+20
    while time.time()<e and not has('READY'): time.sleep(.3)
    a.shot('sf2.png'); o('sg.start',os.path.exists(d+'/started.txt') and bool(has('READY')),'STAND-IN: the .bat opens in its own window and the light goes green: '+str(has('ENGINE'))); a.kill()
def installer():
    exe=glob.glob(ROOT+'inst/*.exe')[0]; r=subprocess.run([exe,'/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/LOG='+OUT+'install.txt'],timeout=300).returncode; d=glob.glob('C:/Program Files/**/Hybrid Studio 2.0.exe',recursive=True); o('win.install',r==0 and bool(d),f'{os.path.basename(exe)} {os.path.getsize(exe)>>20} MB, silent install exit {r}, {d}')
    if d:
        app=os.path.dirname(d[0]); print(os.listdir(app)); p=subprocess.Popen([d[0]]); time.sleep(8); ImageGrab.grab().save(OUT+'installed.png'); o('win.installed_runs',p.poll() is None,'the installed, unmodified app starts: '+str([t for t in titles() if 'Hybrid' in t]))
        U.PostMessageW(U.FindWindowW(None,'Hybrid Studio 2.0'),0x10,0,0); time.sleep(3); o('win.installed_quits',p.poll()==0,f'exit code {p.poll()}'); p.poll() is None and p.kill()
        u=glob.glob(app+'/unins*.exe'); r=subprocess.run([u[0],'/VERYSILENT','/SUPPRESSMSGBOXES'],timeout=120).returncode; time.sleep(4); o('win.uninstall',not os.path.exists(d[0]),f'exit {r}; left behind: {os.listdir(app) if os.path.isdir(app) else "nothing"}')
bigscreen(); part=sys.argv[1:]; D={k:v['def'] for k,v in PARR.items()}; rc=0; os.environ.pop('TAG',None)
try:
    if part[0] in('shell','files','song','installer','lanes13'): globals()[part[0]]()
    else:
        fs=[]
        for i in range(1,5): f=T+f'tone {i}.wav'; tone(f,110*i,9); fs.append(f)
        fresh=lambda:App(); a=fresh(); a.cmd('drop _ 700 400 '+' '.join('"%s"'%f for f in fs)); time.sleep(1.5); print(a.cmd('lanes'))
        for j in part:
            j={'page:0':'page:0,^lane','page:2':'page:2,^(eq|comp|lim|master|clip)','page:4':'page:4,^rack','page:6':'page:6,^bf_(genre|key$|scale|bars|density|variation|humanize|set_tempo|on$|master|rev_|dly_)','page:7':'page:7,^song'}.get(j,j); rec={}; t=time.time()
            for att in range(2):
                try: run(a,j,rec); break
                except RuntimeError as e: rec['error%d|%s'%(att,j)]=str(e); print(j,'ERR',e,flush=True); a.kill(); time.sleep(1); a=fresh()
            json.dump(rec,open(OUT+'gg_w_'+re.sub(r'[^a-z0-9]','_',j)+'.json','w')); bad=[]
            for k,v in rec.items():
                if isinstance(v,str): bad.append((k,v)); continue
                p=v['param']; rs=v.get('reset')
                if p not in v.get('move',{}) or (rs is not None and abs(rs[0]-rs[1])>max(1e-3,abs(rs[1])*1e-3)) or ('learn' in v and not v['learn']) or v.get('cleared') is False: bad.append((k,p in v.get('move',{}),rs,v.get('learn'),v.get('cleared')))
            print(j,len(rec),'controls',round(time.time()-t),'s; not right:',bad,'JUMPS',len(a.jumps),a.jumps[:5],flush=True); a.jumps=[]
        a.kill()
except Exception as e:
    import traceback; traceback.print_exc(); rc=1
    try: a.shot('error.png')
    except Exception: pass
json.dump(RES,open(OUT+'res_'+re.sub(r'[^a-z0-9]','_',part[0])+'.json','w'),indent=0); sys.exit(rc)
