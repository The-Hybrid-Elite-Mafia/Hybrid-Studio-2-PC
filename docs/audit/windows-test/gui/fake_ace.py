"""Stand-in for ACE-Step 1.5: same addresses and answers, but the 'song' is a plain test tone."""
import json,sys,time,threading,wave,struct,math,io
from http.server import *
port=int(sys.argv[1]); log=open(sys.argv[2],'a',buffering=1); delay=float(sys.argv[3]) if len(sys.argv)>3 else 4; tasks={}
def tone(sec,f):
    b=io.BytesIO(); w=wave.open(b,'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000); n=int(sec*48000); cyc=[int(9000*math.sin(2*math.pi*f*i/48000)) for i in range(48000)]; one=struct.pack('<%dh'%96000,*[v for x in cyc for v in(x,x)]); w.writeframes((one*(int(sec)+1))[:n*4]); w.close(); return b.getvalue()
class H(BaseHTTPRequestHandler):
    def log_message(s,*a): pass
    def out(s,o,c=200,ct='application/json'):
        b=o if isinstance(o,bytes) else json.dumps(o).encode(); s.send_response(c); s.send_header('Content-Type',ct); s.send_header('Content-Length',str(len(b))); s.end_headers(); s.wfile.write(b)
    def do_GET(s):
        if s.path=='/health': return s.out({'data':{'status':'ok'}})
        if s.path.startswith('/a/'): t,i=s.path[3:].split('.')[0].split('_'); return s.out(tone(tasks[t]['r']['audio_duration'],220*(int(i)+1)),ct='audio/wav')
        s.out({'error':'nope'},404)
    def do_POST(s):
        r=json.loads(s.rfile.read(int(s.headers['Content-Length']))); log.write(json.dumps({'path':s.path,'auth':s.headers.get('Authorization'),'body':r})+'\n')
        if s.path=='/release_task':
            t='t%d'%(len(tasks)+1); tasks[t]=dict(r=r,at=time.time())
            if 'FAILNOW' in r['prompt']: return s.out({'error':'stand-in says no'})
            return s.out({'data':{'task_id':t}})
        t=r['task_id_list'][0]; q=tasks[t]; done=time.time()-q['at']>delay; res=[dict(file=f'/a/{t}_{i}.wav',prompt=q['r']['prompt'],lyrics=q['r']['lyrics'],metas=dict(bpm=q['r'].get('bpm',97),duration=q['r']['audio_duration'],keyscale=q['r'].get('key_scale','A minor'))) for i in range(q['r']['batch_size'])]
        s.out({'data':[dict(task_id=t,status=1 if done else 0,progress_text='step %d'%(time.time()-q['at']),result=json.dumps(res) if done else '')]})
ThreadingHTTPServer(('127.0.0.1',port),H).serve_forever()
