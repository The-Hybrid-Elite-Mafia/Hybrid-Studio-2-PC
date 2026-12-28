"""Installer test on a clean Windows machine in the cloud: real mouse, real keyboard, the real Setup.exe.
usage: setuptest.py fresh|update NEW_SETUP.exe [OLD_SETUP.exe]"""
import ctypes,ctypes.wintypes as W,glob,hashlib,json,math,os,re,struct,subprocess,sys,time,traceback,wave,winreg
from PIL import ImageGrab
from pywinauto import Desktop,mouse,keyboard
U=ctypes.windll.user32; U.SetProcessDPIAware(); OUT='out\\'; os.makedirs(OUT,exist_ok=True)
PART,NEW=sys.argv[1],os.path.abspath(sys.argv[2]); OLD=os.path.abspath(sys.argv[3]) if len(sys.argv)>3 else None
VER='2.2.0'; APPID='{356D2FD7-D7AA-4AE0-9757-94932AB026DD}_is1'; EXE='Hybrid Studio 2.0.exe'
PF=r'C:\Program Files\Hybrid Elite Mafia\Hybrid Studio 2.0'; HOME=os.environ['USERPROFILE']; DOCS=HOME+r'\Documents\Hybrid Elite Mafia'; ROAM=os.environ['APPDATA']+r'\Hybrid Elite Mafia'
RES=[]; K=0; sys.stdout.reconfigure(encoding='utf8',errors='replace')
def ok(name,good,ev=''): RES.append([name,'PASS' if good else 'FAIL',str(ev)[:600]]); print(RES[-1][1],'|',name,'|',ev,flush=True); return good
def shot(n):
    global K; K+=1
    try: ImageGrab.grab().save(f'{OUT}{PART}-{K:02d}-{n}.png')
    except Exception as e: print('no picture',e)
def wait(f,t=30,step=.25):
    e=time.time()+t
    while time.time()<e:
        try: r=f()
        except Exception: r=None
        if r: return r
        time.sleep(step)
    return None
class DM(ctypes.Structure): _fields_=[('n',ctypes.c_wchar*32),('a',W.WORD),('b',W.WORD),('dmSize',W.WORD),('c',W.WORD),('dmFields',W.DWORD),('u',ctypes.c_byte*16),('d',ctypes.c_short*5),('f',ctypes.c_wchar*32),('g',W.WORD),('h',W.DWORD),('dmW',W.DWORD),('dmH',W.DWORD),('i',W.DWORD*2),('x',W.DWORD*8)]
def bigscreen():
    m=DM(); m.dmSize=ctypes.sizeof(DM); i=0; best=None
    while U.EnumDisplaySettingsW(None,i,ctypes.byref(m)):
        i+=1
        if m.dmW>=1600 and m.dmH>=900 and (best is None or m.dmW*m.dmH<best[0]*best[1]): best=(m.dmW,m.dmH)
    if best: m.dmW,m.dmH=best; m.dmFields=0x180000; U.ChangeDisplaySettingsW(ctypes.byref(m),0)
    print('screen',U.GetSystemMetrics(0),U.GetSystemMetrics(1))
def wins(pid=None,cls=None):
    r=[]
    @ctypes.WINFUNCTYPE(W.BOOL,W.HWND,W.LPARAM)
    def f(h,l):
        if U.IsWindowVisible(h):
            t=ctypes.create_unicode_buffer(400); U.GetWindowTextW(h,t,400); c=ctypes.create_unicode_buffer(200); U.GetClassNameW(h,c,200); p=W.DWORD(); U.GetWindowThreadProcessId(h,ctypes.byref(p)); q=W.RECT(); U.GetWindowRect(h,ctypes.byref(q))
            if (pid is None or p.value==pid) and (cls is None or c.value==cls): r.append(dict(h=h,t=t.value,c=c.value,pid=p.value,r=(q.left,q.top,q.right,q.bottom)))
        return True
    U.EnumWindows(f,0); return r
def boxes(): return [w for w in wins(cls='#32770') if not any('paging file' in k[2] for k in kids(w['h']))]    # not Windows' own message about its paging file
def kids(h):
    r=[]
    @ctypes.WINFUNCTYPE(W.BOOL,W.HWND,W.LPARAM)
    def f(c,l):
        t=ctypes.create_unicode_buffer(600); U.GetWindowTextW(c,t,600); n=ctypes.create_unicode_buffer(200); U.GetClassNameW(c,n,200)
        if U.IsWindowVisible(c): r.append((c,n.value,t.value.replace('&',''),bool(U.IsWindowEnabled(c))))
        return True
    U.EnumChildWindows(h,f,0); return r
def press(h): U.PostMessageW(h,0xF5,0,0)
def ps(c): return subprocess.run(['powershell','-NoProfile','-Command',c],capture_output=True,text=True).stdout.strip()
def procs(): return [int(x) for x in ps("(Get-Process 'Hybrid Studio 2.0' -ErrorAction SilentlyContinue).Id").split()]
def exever(p): return ps(f"(Get-Item '{p}').VersionInfo.FileVersion")
def uninst():
    r=[]
    for v in (winreg.KEY_WOW64_64KEY,winreg.KEY_WOW64_32KEY):
        for hv in (winreg.HKEY_LOCAL_MACHINE,winreg.HKEY_CURRENT_USER):
            try:
                k=winreg.OpenKey(hv,r'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall',0,winreg.KEY_READ|v)
                for i in range(winreg.QueryInfoKey(k)[0]):
                    n=winreg.EnumKey(k,i); s=winreg.OpenKey(k,n)
                    try: d=winreg.QueryValueEx(s,'DisplayName')[0]
                    except OSError: continue
                    if 'Hybrid Studio' in d or n==APPID:
                        e=(n,d,winreg.QueryValueEx(s,'DisplayVersion')[0],winreg.QueryValueEx(s,'UninstallString')[0].strip('"'))
                        if e not in r: r.append(e)
            except OSError: pass
    return r
def snap(*roots):
    """every file and folder: name, size, last-write time, SHA-256"""
    d={}
    for root in roots:
        for b,ds,fs in os.walk(root):
            for x in ds: d[os.path.join(b,x)]='folder'
            for x in fs:
                p=os.path.join(b,x); s=os.stat(p); d[p]=(s.st_size,s.st_mtime_ns,hashlib.sha256(open(p,'rb').read()).hexdigest())
    return d
def differ(a,b): return [('gone' if p not in b else 'new' if p not in a else 'changed',p) for p in sorted({*a,*b}) if a.get(p)!=b.get(p)]
# ---- the app, driven by real mouse and keys. Places are fractions of the window (the picture never changes shape).
class App:
    def __init__(s,exe,args=(),attach=None):
        if attach: s.pid=attach
        else: s.p=subprocess.Popen([exe,*args]); s.pid=s.p.pid
        s.w=wait(lambda:[w for w in wins(s.pid) if w['r'][2]-w['r'][0]>900],40); assert s.w,'the app window did not open'; s.w=s.w[0]; time.sleep(2.5)
    def alive(s): return s.pid in procs()
    def front(s): U.SetForegroundWindow(s.w['h'])
    def at(s,x,y):    # x,y as measured in a 2196 x 1234 window
        r=W.RECT(); U.GetWindowRect(s.w['h'],ctypes.byref(r)); return (int(r.left+x/2196*(r.right-r.left)),int(r.top+y/1234*(r.bottom-r.top)))
    def click(s,x,y,b='left',t=.35): mouse.move(coords=s.at(x,y)); time.sleep(.08); mouse.click(button=b,coords=s.at(x,y)); time.sleep(t)
    def tab(s,n): s.click({'MIXER':517,'SEQUENCER':639,'MASTER':762,'RACK':1007,'SONG FORGE':1406}[n],218,t=.7)
    def step(s,lane,n): g=(450.5,241,1292,637); s.click(450+166.4+(1292-166.4)/32*(n-.5),241+637/13*(lane-.5))
    def x(s): s.click(2041,97,t=1)
    def others(s): return [w for w in wins(s.pid) if w['h']!=s.w['h'] and w['r'][2]-w['r'][0]>40]
    def ui(s,h=None):
        r=[]
        try: every=Desktop(backend='uia').window(handle=h or s.w['h']).descendants()
        except Exception: every=[]    # the window closed while it was being read
        for c in every:
            try: q=c.rectangle(); r.append((c.element_info.control_type,c.element_info.name or '',(q.left,q.top,q.right,q.bottom),c))
            except Exception: pass
        return r
    def hit(s,name,h=None,t=.8,k=0,typ=None):
        for hh in ([h] if h else [w['h'] for w in s.others()]+[s.w['h']]):
            z=[c for c in s.ui(hh) if (c[1]==name or c[1].startswith(name+' ')) and (typ is None or c[0]==typ)]
            if len(z)>k: q=z[k][2]; mouse.click(coords=((q[0]+q[2])//2,(q[1]+q[3])//2)); time.sleep(t); return True
        return False
    def question(s): 
        w=[w for w in s.others() if 'ave your work' in w['t'] or any('ave your work' in c[1] for c in s.ui(w['h']))]; return w[0]['h'] if w else None
    def texts(s): return [c[1] for w in s.others()+[s.w] for c in s.ui(w['h']) if c[1]]
def filedlg(path,name):
    d=wait(lambda:boxes(),12); assert d,'no file window for '+name; time.sleep(.6); keyboard.send_keys(path.replace('(','{(}').replace(')','{)}'),with_spaces=True,pause=.01); shot(name); keyboard.send_keys('{ENTER}'); time.sleep(1.5)
def edits(a):
    import win32clipboard as C; r=[]
    for w in a.others():
        for c in a.ui(w['h']):
            if c[0]=='Edit':
                q=c[2]; mouse.click(coords=((q[0]+q[2])//2,(q[1]+q[3])//2)); time.sleep(.2); C.OpenClipboard(); C.EmptyClipboard(); C.CloseClipboard(); keyboard.send_keys('^a^c'); time.sleep(.3); C.OpenClipboard()
                try: r.append(C.GetClipboardData(C.CF_UNICODETEXT))
                except Exception: r.append('')
                C.CloseClipboard()
    return r
def export(a,path,streaming=False):
    a.front(); a.click(1098,20,t=.3); keyboard.send_keys('^e'); wait(a.others,8); time.sleep(.6)
    if streaming: a.hit('STREAMING',t=.5); shot('streaming-on')
    a.hit('Export',typ='Button',t=.8); filedlg(path,'export-save')
    if streaming:
        t=wait(lambda:[x for x in a.texts() if 'Measured from the finished file' in x],40); shot('streaming-result'); a.hit('OK'); return t[0] if t else ''
    wait(lambda:os.path.exists(path) and not a.others(),40); time.sleep(.5); return ''
def boxtext(h):
    try: return boxtext_(h)
    except Exception: return ''    # it closed while it was being read
def boxtext_(h): return ' '.join(t for _,c,t,_ in kids(h) if t) or ' '.join(c.element_info.name or '' for c in Desktop(backend='uia').window(handle=h).descendants())
def pressbox(h,word):
    for c,n,t,e in kids(h):
        if t==word: press(c); return True
    try:
        for c in Desktop(backend='uia').window(handle=h).descendants():
            if c.element_info.name==word: c.click_input(); return True
    except Exception: pass
    return False
def wizard(tag,stop=None,limit=180):
    """clicks through the real Setup window the way a person does. Returns the pages seen."""
    pages=[]; e=time.time()+limit; last=0
    while time.time()<e:
        f=wins(cls='TWizardForm')
        if not f:
            if pages and time.time()-last>4: break
            time.sleep(.3); continue
        last=time.time(); h=f[0]['h']; ks=kids(h); tx=[t for _,n,t,_ in ks if n=='TNewStaticText' and t]; head=tx[0] if tx else ''
        for c,n,t,en in ks:
            if n=='TNewRadioButton' and t.startswith('I accept'): press(c); time.sleep(.3)
        b={t.strip(' ><'):(c,en) for c,n,t,en in ks if n=='TNewButton'}; nxt=next((q for q in ('Finish','Install','Next') if q in b and b[q][1]),None)
        if nxt is None: time.sleep(.3); continue
        if not pages or pages[-1]!=head+' ['+nxt+']': pages.append(head+' ['+nxt+']'); shot(tag+'-'+nxt)
        if stop==nxt: return pages
        press(b[nxt][0]); time.sleep(.8)
    return pages
def finish():
    json.dump(RES,open(f'{OUT}{PART}.json','w'),indent=1); bad=[r for r in RES if r[1]!='PASS']
    print(f'\n==== {PART}: {len(RES)-len(bad)} PASS, {len(bad)} FAIL'); [print('FAIL',r) for r in bad]; sys.exit(1 if bad else 0)
def browsers(): return ps("Get-CimInstance Win32_Process | Where-Object {$_.CommandLine -match 'Manual.index.html'} | ForEach-Object {$_.Name+' '+$_.CommandLine}")
def manual(a):
    a.front(); a.click(1098,1000,t=.3); before={w['h'] for w in wins()}; keyboard.send_keys('{F1}')
    new=lambda:[w for w in wins() if w['h'] not in before]; page=lambda:[w for w in new() if 'User Manual' in w['t']]; t=wait(page,15); shot('manual-F1')
    for i in range(12):    # a brand new Windows: Edge shows its welcome pages first; click through them like a person
        if t: break
        z=[(c[1],c[2]) for w in new() for c in a.ui(w['h']) if c[0] in('Button','Hyperlink') and c[1]]; print('EDGE',[w['t'] for w in new()],[n for n,_ in z][:30])
        n=next((q for k in('without signing','without your data','Not now','Skip','No thanks','Confirm','Finish','Start browsing','Continue','Next','Accept','Got it') for q in z if k in q[0]),None)
        if n: q=n[1]; mouse.click(coords=((q[0]+q[2])//2,(q[1]+q[3])//2))
        t=wait(page,3)
    time.sleep(2); shot('manual-page'); cl=browsers()
    ok('F1 opens the manual in the web browser',bool(t),(t[0]['t'] if t else [w['t'] for w in wins()])); ok('the manual that opened is the installed one','Hybrid Elite Mafia' in cl and 'index.html' in cl,cl[:300])
    [U.PostMessageW(w['h'],0x10,0,0) for w in new() if w['c'].startswith('Chrome_WidgetWin')]; time.sleep(2); a.front(); time.sleep(.5)
def unsaved(a,exe):
    a.tab('SEQUENCER'); a.step(3,1); a.step(3,5); shot('two-steps-lit'); a.x(); q=wait(a.question,6); shot('asks-before-closing'); ok('X with unsaved work: it asks first',q and a.alive(),a.texts()[:8])
    a.hit('Cancel',q); time.sleep(1); ok('Cancel: the app stays open',a.alive() and not a.question())
    a.front(); keyboard.send_keys('%{F4}'); q=wait(a.question,6); ok('Alt+F4 with unsaved work: it asks too',q and a.alive()); a.hit('Cancel',q); time.sleep(.6)
    a.x(); q=wait(a.question,6); a.hit('Save',q,1.5); P=DOCS+r'\Projects\Unsaved Test.hemproj'; filedlg(P,'save-window'); ok('Save: the project file is written, then the app closes',wait(lambda:os.path.exists(P) and not a.alive(),15),P)
    x=open(P,encoding='utf8',errors='replace').read() if os.path.exists(P) else ''; b=App(exe); ok('opens again with the saved project',b.alive()); b.tab('SEQUENCER'); shot('reopened'); b.x(); ok('nothing changed: it closes without asking',wait(lambda:not b.alive(),10))
    b=App(exe); b.tab('SEQUENCER'); b.step(5,2); b.x(); q=wait(b.question,6); b.hit("Don't Save",q); ok("Don't Save: closes and leaves the file alone",wait(lambda:not b.alive(),10) and open(P,encoding='utf8',errors='replace').read()==x)
def files_match():
    bad=[]; n=0
    for src,dst in (('Assets\\Manual','Manual'),('Assets\\Faceplates','Assets\\Faceplates')):
        for p in glob.glob(src+'\\**',recursive=True):
            if os.path.isdir(p) or (dst!='Manual' and not p.endswith('.png')): continue
            n+=1; q=PF+'\\'+dst+p[len(src):]
            if not os.path.exists(q) or open(p,'rb').read()!=open(q,'rb').read(): bad.append(q)
    return ok(f'all {n} manual and faceplate files are there and identical to the repo',not bad and n>90,bad[:4])
def links(): return glob.glob(r'C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Hybrid Elite Mafia\*')+glob.glob(r'C:\Users\*\Desktop\Hybrid Studio*.lnk')+glob.glob(HOME+r'\AppData\Roaming\Microsoft\Windows\Start Menu\Programs\Hybrid Elite Mafia\*')
def uninstall(keep):
    u=uninst()[0][3]; before=snap(*keep); a=App(PF+'\\'+EXE); subprocess.Popen([u])
    d=wait(boxes,20); t=boxtext(d[0]['h']) if d else ''; shot('uninstall-question'); ok('Uninstall asks if you are sure','remove' in t,t); d and pressbox(d[0]['h'],'Yes')
    d=wait(lambda:[w for w in boxes() if 'running' in boxtext(w['h'])],15); t=boxtext(d[0]['h']) if d else ''; shot('uninstall-while-open'); ok('Uninstall with the app open: asks you to close it, does not kill it','running' in t and a.alive(),t)
    a.x(); q=a.question(); q and a.hit("Don't Save",q); wait(lambda:not a.alive(),10); d and pressbox(d[0]['h'],'OK'); time.sleep(1.5)
    e=time.time()+60; t=''
    while time.time()<e:
        d=boxes()
        if d and 'successfully' in boxtext(d[0]['h']): t=boxtext(d[0]['h']); shot('uninstall-done'); pressbox(d[0]['h'],'OK'); break
        time.sleep(.4)
    time.sleep(2); ok('Uninstall finishes',bool(t),t); ok('the app folder is gone',not os.path.exists(PF),glob.glob(PF+'\\**',recursive=True)[:5]); ok('Start menu and desktop icons are gone',not links(),links()); ok('gone from the Windows app list',not uninst(),uninst())
    try: winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,r'Software\Classes\HybridEliteMafia.HemProject'); g=False
    except OSError: g=True
    ok('.hemproj link removed',g); after=snap(*keep); D=[x for x in differ(before,after) if not x[1].endswith('.settings')]
    ok(f'uninstall leaves settings, projects, presets and everything else kept alone ({len(before)} files and folders)',not D and set(before)<=set(after),D[:5])
def main_fresh():
    ok('clean machine: no Hybrid Studio before the test',not uninst() and not os.path.exists(PF) and not os.path.exists(ROAM))
    p=subprocess.Popen([NEW,'/LOG='+os.path.abspath(OUT+'fresh-setup.log')]); pages=wizard('setup'); ok('Setup runs through its pages to Finish',pages and 'Finish' in pages[-1],pages)
    got=wait(procs,20); ok('"Launch" on the last page starts the app',bool(got),got); u=uninst(); ok('in the Windows app list, version '+VER,len(u)==1 and u[0][2]==VER,u)
    ok('the app file says version '+VER,exever(PF+'\\'+EXE).startswith(VER),exever(PF+'\\'+EXE)); files_match(); ok('Start menu icons',len([l for l in links() if 'Start Menu' in l])>=5,links())
    a=App(None,attach=got[0]); shot('app-open'); ok('the app window opens',a.alive() and a.w['r'][2]>900,a.w); ui=a.ui(); print('CONTROLS',[(c[0],c[1]) for c in ui][:60]); manual(a); unsaved(a,PF+'\\'+EXE)
    P=DOCS+r'\Projects\Unsaved Test.hemproj'; os.startfile(P); g=wait(procs,20); ok('double-click on a project file opens the app',bool(g),g)
    if g: b=App(None,attach=g[0]); b.x(); wait(lambda:not b.alive(),10)
    uninstall([DOCS,ROAM])
def tone(p,f,secs=4):
    with wave.open(p,'wb') as w: w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); w.writeframes(b''.join(struct.pack('<hh',*(int(9000*math.sin(6.2832*f*i/48000)),)*2) for i in range(48000*secs)))
def main_update():
    ACE=r'C:\ACE-Step-1.5'; ACE2=DOCS+r'\ACE-Step-1.5'
    for r in (ACE,ACE2):    # stand-in folders: same layout idea, made-up contents
        for d in ('checkpoints\\model','python\\Lib','outputs'): os.makedirs(r+'\\'+d,exist_ok=True)
        open(r+'\\start_api_server.bat','w').write('@echo stand-in\n'); open(r+'\\checkpoints\\model\\weights.safetensors','wb').write(os.urandom(5_000_000)); open(r+'\\python\\python.exe','wb').write(os.urandom(20000))
        for i in range(150): open(f'{r}\\python\\Lib\\m{i}.py','w').write(f'x={i}\n')
        open(r+'\\outputs\\take 1.wav','wb').write(os.urandom(300000))
    p=subprocess.run([OLD,'/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/TASKS=desktopicon,fileassoc']); u=uninst(); ok('old version 2.1.0 installed first',len(u)==1 and u[0][2]=='2.1.0',u)
    os.makedirs(HOME+r'\Music',exist_ok=True); stem=HOME+r'\Music\Test Stem.wav'; tone(stem,220,12); a=App(PF+'\\'+EXE); shot('old-app'); a.front()
    keyboard.send_keys('^o'); filedlg(stem,'old-open-stem'); a.tab('SEQUENCER'); [a.step(2,n) for n in (5,13,21,29)]; shot('old-steps')
    # a preset saved by the old app itself: rack slot 1 = module 06, SAVE AS
    a.tab('RACK'); a.click(778,341,t=.8); print('LIST',[(c[0],c[1]) for w in a.others() for c in a.ui(w['h'])][:12]); shot('old-slot-list')
    if not a.hit('06',t=1): keyboard.send_keys('{DOWN 7}{ENTER}'); time.sleep(1)
    a.click(1058,341,t=2.5); m=[w for w in a.others() if w['r'][2]-w['r'][0]>600]; shot('old-plugin'); name='My Breath Preset'; pf=ROAM+r'\Presets'
    def pmenu(a,m): print('presets button',a.hit('presets',m[0]['h'],t=1.2))
    if m:
        z=[c for c in a.ui(m[0]['h']) if c[0]=='Slider']; q=z[0][2]; x,y=(q[0]+q[2])//2,(q[1]+q[3])//2; mouse.press(coords=(x,y))
        for i in range(1,6): mouse.move(coords=(x,y-i*8)); time.sleep(.03)
        mouse.release(coords=(x,y-40)); time.sleep(.4)
        pmenu(a,m); shot('old-preset-menu'); a.hit('Save As New Preset...',t=1); q=[c for w in a.others() for c in a.ui(w['h']) if c[0]=='Edit']; q and mouse.click(coords=((q[-1][2][0]+q[-1][2][2])//2,(q[-1][2][1]+q[-1][2][3])//2)); time.sleep(.3); keyboard.send_keys(name,with_spaces=True); shot('old-preset-name'); keyboard.send_keys('{ENTER}'); time.sleep(1); U.PostMessageW(m[0]['h'],0x10,0,0); time.sleep(.6)
    pre=glob.glob(pf+'\\**\\*.hempreset',recursive=True); ok('old app saved a plugin preset',len(pre)==1,pre)
    a.front(); a.tab('SONG FORGE'); a.click(1686,268,t=1.2); shot('old-songforge-setup')
    dlg=[w for w in a.others()]; ed=[c for w in dlg for c in a.ui(w['h']) if c[0]=='Edit']
    if ed: q=ed[0][2]; mouse.click(coords=(q[2]-10,(q[1]+q[3])//2)); keyboard.send_keys('^a'+ACE.replace(' ','{SPACE}')); time.sleep(.4); shot('old-songforge-folder'); a.hit('SAVE',t=1)
    P=DOCS+r'\Projects\My Old Song.hemproj'; a.front(); a.click(1098,1010,t=.3); keyboard.send_keys('^s'); filedlg(P,'old-save'); ok('old app saved a project',os.path.exists(P),P)
    a.front(); a.x(); a.others() and shot('old-close'); ok('old app closed',wait(lambda:not a.alive(),12)); sf=[f for f in glob.glob(ROAM+r'\**\*.settings',recursive=True)+glob.glob(os.environ['APPDATA']+r'\**\SongForge.settings',recursive=True)]; tx={f:open(f,encoding='utf8',errors='replace').read() for f in sf}
    ok('old settings hold his last project and his ACE-Step folder',any('My Old Song' in t for t in tx.values()) and any('ACE-Step-1.5' in t for t in tx.values()),list(tx)); projtext=open(P,encoding='utf8',errors='replace').read()
    KEEP=[DOCS,ROAM,ACE,HOME+r'\Music']
    # the old app is open with unsaved work when Setup starts
    a=App(PF+'\\'+EXE); a.tab('SEQUENCER'); a.step(4,3); before=snap(*KEEP); subprocess.Popen([NEW,'/LOG='+os.path.abspath(OUT+'update-setup.log')]); d=wait(lambda:boxes(),40); t=boxtext(d[0]['h']) if d else ''; shot('update-while-old-open')
    ok('update with the old app open: Setup asks you to close it, and does not touch it','running' in t and a.alive(),t); d and pressbox(d[0]['h'],'OK'); time.sleep(2); d=boxes(); ok('pressing OK too early just asks again',bool(d) and a.alive())
    a.front(); a.click(1098,20,t=.2); keyboard.send_keys('^s'); time.sleep(1.5); ok('his unsaved work can still be saved in the old app',open(P,encoding='utf8',errors='replace').read()!=projtext); projtext=open(P,encoding='utf8',errors='replace').read(); a.x(); ok('old app closed by hand',wait(lambda:not a.alive(),12)); before=snap(*KEEP)
    d=boxes(); d and pressbox(d[0]['h'],'OK'); pages=wizard('update',stop='Finish'); ok('update runs through to Finish',pages and 'Finish' in pages[-1],pages); after=snap(*KEEP); D=differ(before,after)
    na=sum(p.startswith(ACE) or p.startswith(ACE2) for p in before); ok(f'ACE-Step folders untouched: {na} files and folders, same bytes, same dates',na>300 and not [x for x in D if 'ACE-Step' in x[1]],[x for x in D if 'ACE-Step' in x[1]][:4])
    ok(f'settings, projects, presets, songs untouched: {len(before)-na} files and folders, same bytes, same dates',not [x for x in D if 'ACE-Step' not in x[1]],D[:6]); log=open(OUT+'update-setup.log',encoding='utf8',errors='replace').read(); ok("Setup's own log never mentions ACE-Step",'ACE-Step' not in log.replace('ACE-Step.lnk','') and len(log)>2000,len(log))
    u=uninst(); ok('one app in the Windows list, now '+VER,len(u)==1 and u[0][2]==VER,u); ok('the app file says '+VER,exever(PF+'\\'+EXE).startswith(VER)); files_match()
    f=wins(cls='TWizardForm'); [press(c) for c,n,t,e in kids(f[0]['h']) if t.strip()=='Finish']; g=wait(procs,20); a=App(None,attach=g[0]); shot('new-app-first-open'); names=[c[1] for c in a.ui()]
    W1,W2,WS=[os.path.abspath(OUT+n) for n in ('export-normal-1.wav','export-normal-2.wav','export-streaming.wav')]; h=lambda p:hashlib.sha256(open(p,'rb').read()).hexdigest() if os.path.exists(p) else None
    export(a,W1); t=export(a,WS,True); export(a,W2)
    ok('STREAMING on: file written, numbers shown',os.path.exists(WS) and 'LUFS' in t,t.replace('\n',' | ')); ok('normal export is the same, byte for byte, before and after a STREAMING one',h(W1) and h(W1)==h(W2) and len(set(open(W1,'rb').read()[200000:260000]))>50,(h(W1),h(W2)))
    ok('his last project opens by itself, stem lane named',any('Test Stem' in n for n in names),names[:60]); a.tab('SEQUENCER'); shot('new-app-sequencer'); a.tab('RACK'); a.click(1058,341,t=2.5); m=[w for w in a.others() if w['r'][2]-w['r'][0]>600]; ok('his rack plugin is still loaded and opens',m and 'Breath' in m[0]['t'],m)
    if m: pmenu(a,m); a.hit('My Presets',t=.8); tt=a.texts(); shot('new-preset-menu'); ok('his preset is in My Presets',name in tt,[x for x in tt if len(x)<40][:30]); a.hit(name,t=.8); shot('new-preset-loaded'); U.PostMessageW(m[0]['h'],0x10,0,0); time.sleep(.6)
    else: ok('his preset is in My Presets',False,'plugin window did not open')
    a.front(); a.tab('SONG FORGE'); a.click(1686,268,t=1.2); shot('new-songforge-setup'); vals=edits(a)
    ok('Song Forge still has his ACE-Step folder',any(ACE in v for v in vals),vals); a.hit('CANCEL',t=.8); ok('opening the new app did not touch ACE-Step',not [x for x in differ({k:v for k,v in before.items() if 'ACE-Step' in k},{k:v for k,v in snap(ACE,DOCS).items() if 'ACE-Step' in k})])
    # new app opened after Setup already started, with unsaved work
    a.front(); a.x(); q=wait(a.question,3); q and a.hit("Don't Save",q); wait(lambda:not a.alive(),10); subprocess.Popen([NEW,'/LOG='+os.path.abspath(OUT+'late-setup.log')]); wizard('late',stop='Install'); inst=snap(PF); a=App(PF+'\\'+EXE); a.tab('SEQUENCER'); a.step(6,3); f=wins(cls='TWizardForm'); [press(c) for c,n,t,e in kids(f[0]['h']) if t.strip()=='Install']; time.sleep(6); shot('late-1'); f=wins(cls='TWizardForm'); [print('LATE',k[1:]) for k in kids(f[0]['h'])]
    b=[c for c,n,t,e in kids(f[0]['h']) if n=='TNewButton' and t.strip(' ><') in('Next','Install') and e]; b and press(b[0]); q=wait(a.question,45); shot('late-2'); ok('app opened during Setup with unsaved work: it asks, work not lost',a.alive() and q,a.texts()[:6]); q and a.hit('Cancel',q); time.sleep(2); ok('Cancel there keeps the app open',a.alive()); shot('late-3')
    d=boxes(); d and (print('LATEBOX',boxtext(d[0]['h'])),any(pressbox(d[0]['h'],k) for k in ('Cancel installation','Cancel','Abort'))); time.sleep(3)
    f=wins(cls='TWizardForm'); 
    if f: [press(c) for c,n,t,e in kids(f[0]['h']) if t.strip()=='Cancel']; time.sleep(1); d=boxes(); d and pressbox(d[0]['h'],'Yes'); time.sleep(3)
    f=wins(cls='TWizardForm'); f and [press(c) for c,n,t,e in kids(f[0]['h']) if t.strip() in('Finish','Cancel')]; time.sleep(2); shot('late-4'); ok('app still open and still installed after cancelling Setup',a.alive() and not differ(inst,snap(PF)),differ(inst,snap(PF))[:4]); ok('Setup has gone away',not wins(cls='TWizardForm') and not boxes(),[boxtext(w['h']) for w in boxes()]); a.front(); a.x(); q=wait(a.question,5); q and a.hit("Don't Save",q); wait(lambda:not a.alive(),10)
    uninstall(KEEP)
bigscreen(); subprocess.run('taskkill /im ServerManager.exe /f',shell=True,capture_output=True)
try: dict(fresh=main_fresh,update=main_update)[PART]()
except Exception: shot('stopped'); ok('test script ran to the end',False,traceback.format_exc()[-900:]); print([ (w['t'],w['c']) for w in wins()])
finish()
