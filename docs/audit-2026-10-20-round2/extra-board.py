import json, os, re, time
from pathlib import Path
from console import Serial
from nnupdate import Direct
from nntest import Telnet, Report, request, http_request, idle_httpd
r=Report(); ns=Direct(); s=Serial(log='build/audit-2026-10-20-round2/extra-serial.log')
t=Telnet(ns); t.read_until(Telnet.PROMPT); paths=[]
def idle():
    for _ in range(25):
        ps=t.cmd('ps')
        if ' diag ' not in ps and ' httpd ' not in ps: return
        time.sleep(.1)
def keys(b): request(b'I',4,len(b),b)
def screen(): return request(b'V')[0].decode(errors='replace')
def wait_screen(word, timeout=25):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        text=screen().replace('\n','')
        if word in text: return text
        time.sleep(.2)
    raise TimeoutError(word)
def wait_prompt(timeout=8):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        if screen().rstrip().endswith('nnnix$'): return
        time.sleep(.2)
    raise TimeoutError('new console prompt')
def put(p,b):
    t.cmd('test -e '+p)
    assert t.cmd('echo $?').strip()=='1',p
    if p.startswith('/usb/'):
        tmp=f'/home/.rv-upload-{os.getpid()}'
        assert http_request('GET',tmp)[0]==404
        assert http_request('PUT',tmp,b)[0] in (201,204)
        paths.append(tmp)
        t.cmd('cp '+tmp+' '+p)
        assert t.cmd('echo $?').strip()=='0'
        t.cmd('rm '+tmp); paths.remove(tmp)
    else:
        assert http_request('PUT',p,b)[0] in (201,204)
    paths.append(p)
try:
    idle(); before=t.cmd('free')
    uid=f'{os.getpid()%10000:04d}'
    for base in ('/home/.rv','/usb/rv'):
        c=f'{base}{uid}c.sh'; p=f'{base}{uid}p.sh'
        put(c,b'echo child=$1\ninc I\n')
        put(p,('set I 0\nwhile [ $I -lt 4 ]; do\nsh '+c+' $I\necho after-$I\n'
               'done\necho "parent=$1"\nunset I\n').encode())
        out=t.cmd(f"sh {p} 'space arg'",15)+t.cmd('echo $?')
        r.add('nested scripts '+base, re.findall(r'child=(\d+)',out)==['0','1','2','3']
              and re.findall(r'after-(\d+)',out)==['1','2','3','4']
              and 'parent=space arg' in out and out.strip().endswith('0'), out.strip())
    box=f'/home/.rv{uid}.sh'; data=f'/home/.rv{uid}.raw'
    put(box,Path('examples/scripts/raw-box.sh').read_bytes())
    assert http_request('GET',data)[0]==404; paths.append(data)
    keys(b'\r'); wait_prompt()
    expected=bytes(255 if 2<=p<=5 and 24<=x<104 else 0 for p in range(8) for x in range(128))
    for mode in ('Ctrl-C','SW_INT','EOF'):
        keys(b'clear\r'); time.sleep(.2)
        keys(f'sh {box} {data}\r'.encode()); wait_screen('Rectangle ready;',30); time.sleep(.3)
        code,body=http_request('GET',data)
        busy=t.cmd('echo x > /dev/lcd')
        r.add('console bitmap '+mode,code==200 and body==expected and 'busy' in busy)
        if mode=='Ctrl-C': keys(b'\x03')
        elif mode=='EOF': keys(b'\x04')
        else:
            request(b'J',4,0x10200); time.sleep(.2); request(b'J',4,0x10000)
        if mode!='SW_INT': wait_prompt()
        keys(b'echo status=$?\r'); output=wait_screen('status='+('0' if mode=='EOF' else '130'))
        r.add('console release '+mode,'busy' not in t.cmd('echo x > /dev/lcd'),output)
        keys(b'unset OUTPUT\r'); time.sleep(.2)
    idle(); free=t.cmd('free'); stacks=t.cmd('ps')
    floor=int(re.search(r'free (\d+) B',free)[1])
    r.add('LCD plus telnet heap',floor>=5200,free.strip())
    print('CONSOLE STACKS:',stacks,flush=True)
    for used,size in re.findall(r'(\d+)/(\d+)',stacks):
        r.add('stack headroom',int(used)<int(size)-128,f'{used}/{size} B')
    keys(b'exit\r'); wait_screen('Press Enter tolog in.')
    for p in paths: t.cmd('rm '+p)
    paths=[]
    idle(); after=t.cmd('free')
    r.add('extra resources freed',before==after,after.strip())
finally:
    for p in paths:
        try: t.cmd('rm '+p)
        except Exception: pass
    t.send('exit\r\n'); t.close(); s.close()
    Path('build/audit-2026-10-20-round2/extra-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
