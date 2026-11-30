import json, os, re, time
from pathlib import Path
from console import Serial
from nnupdate import Direct
from nntest import Telnet, Report, request, http_request, idle_httpd
r=Report(); n=Direct(); serial=Serial(log='build/audit-2026-10-20-round2/deep-serial.log')
t=Telnet(n);t.read_until(Telnet.PROMPT)
base=f'/home/.r2-{os.getpid()}'
loop=base+'.sh'; paths=[loop,base+'.jobs',base+'.kill',base+'.wait']
key='/bin/.r2-keys';victim=None

def idle():
    for _ in range(30):
        ps=t.cmd('ps')
        if ' diag ' not in ps and ' httpd ' not in ps: return
        time.sleep(.1)
def put(p,data):
    assert http_request('GET',p)[0]==404,p
    assert http_request('PUT',p,data)[0] in (201,204)
def ps_count(): return sum(' nsh ' in l for l in t.cmd('ps').splitlines())
def wait_sessions(count):
    end=time.monotonic()+4
    while time.monotonic()<end:
        if ps_count()==count:return True
        time.sleep(.1)
    return False
def keys(data): request(b'I',4,len(data),data)
def view(): return request(b'V')[0].decode().replace('\n','')
try:
    put(loop,b'while true; do\ntrue\ndone\n')
    put(key,Path('sdk/build/keys.nxe').read_bytes());paths.append(key)
    idle(); before=t.cmd('free')
    t.send('sh '+loop+'\r\n');time.sleep(.2)
    start=time.monotonic();t.send(b'x'*256+b'\x03');t.read_until(Telnet.PROMPT,3)
    dt=time.monotonic()-start
    r.add('full type-ahead Ctrl-C',t.cmd('echo $?').strip()=='130' and dt<1,f'{dt:.3f} s')
    t.send(b'ab\x1b[\x03');t.read_until(Telnet.PROMPT,3)
    r.add('escape then Ctrl-C',t.cmd('echo $?').strip()=='130')
    t.send('sleep 1\r\n');time.sleep(.2)
    t.send(b'x'*40+b'\recho KEEP\r')
    out=t.read_until('\r\nKEEP\r\n',4);t.read_until(Telnet.PROMPT)
    r.add('overflow drops whole line','command not found' not in out,out.strip())
    t.cmd('sleep 30 &')
    out=t.cmd('jobs > '+paths[1]);code,body=http_request('GET',paths[1])
    r.add('jobs redirection',code==200 and b'running  sleep' in body and 'running' not in out,repr(body))
    out=t.cmd('kill %1 > /proc/uptime')
    status=t.cmd('echo $?').strip();jobs=t.cmd('jobs')
    r.add('bad redirection no kill',status=='1' and 'running  sleep' in jobs,out.strip())
    t.cmd('kill %1 > '+paths[2]);t.cmd('wait',5)
    # The killed job may already be reported at the preceding prompt. Start
    # a fresh timed job so completion certainly occurs inside redirected wait.
    t.cmd('sleep 1 &');t.cmd('wait > '+paths[3],5)
    code,body=http_request('GET',paths[2]);r.add('kill redirection',code==200 and not body)
    code,body=http_request('GET',paths[3]);r.add('wait redirection',code==200 and b'done  sleep' in body,repr(body))
    idle();r.add('job resources freed',t.cmd('free')==before)
    for name,cmd in [('script','sh '+loop),('program',key+' spin')]:
        victim=Telnet(n);victim.read_until(Telnet.PROMPT)
        victim.send(cmd+'\r\n');time.sleep(.5)
        r.add('disconnect '+name+' setup',ps_count()==2)
        victim.close();victim=None
        ended=wait_sessions(1);idle()
        r.add('disconnect '+name+' cleanup',ended and t.cmd('free')==before,t.cmd('ps').strip())
    keys(b'\r');time.sleep(.5)
    keys(('sh '+loop+'\r').encode());time.sleep(.4)
    r.add('console loop setup',ps_count()==2)
    t.cmd('sysctl console=off')
    ended=wait_sessions(1);idle()
    r.add('console off cancels loop',ended and t.cmd('free')==before and 'console is off' in view())
    t.cmd('sysctl console=ask');time.sleep(.3)
    r.add('console ask restored','Press Enter' in view())
    idle();r.add('deep resources freed',t.cmd('free')==before,t.cmd('free').strip())
    print('STACKS:',t.cmd('ps'),flush=True)
    r.add('crash record empty',not t.cmd('cat /proc/crash').strip())
    r.add('serial without faults',not any(re.search('PANIC|HardFault|stack overflow',l) for l in serial.lines[:]))
finally:
    if victim:victim.close()
    t.send(b'\x03')
    try:t.read_until(Telnet.PROMPT,2)
    except Exception:pass
    for p in paths:
        try:t.cmd('rm '+p)
        except Exception:pass
    t.send('exit\r\n');t.close();serial.close()
    Path('build/audit-2026-10-20-round2/deep-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
