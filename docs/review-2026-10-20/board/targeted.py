import json,re,time,traceback
from pathlib import Path
from console import Serial
from nntest import Namespace,Telnet,Report,request,http_request,idle_httpd,pattern
out=Path('build/board-review-2026-10-20')
ns=Namespace('eth1');ns.direct=True
r=Report();s=Serial(log=out/'targeted-serial.log');t=Telnet(ns);t.read_until(Telnet.PROMPT)
base='/home/.rv20';paths=[];usb=[]
def put(path,data):
    assert http_request('GET',path)[0]==404,path
    assert http_request('PUT',path,data)[0]==201,path
    paths.append(path)
def clean_idle():
    idle_httpd(t)
    for _ in range(30):
        if ' diag ' not in t.cmd('ps'):return
        time.sleep(.05)
try:
    clean_idle();before=t.cmd('free')
    put('/bin/.rv20div',(out/'division.nxe').read_bytes())
    result=t.cmd('/bin/.rv20div',10);code=t.cmd('echo $?').strip()
    r.add('firmware division ABI',result.strip()=='division: 693 checks, 0 failed' and code=='0',result.strip())
    put('/bin/.rv20usb',(out/'usbflags.nxe').read_bytes())
    result=t.cmd('/bin/.rv20usb',15);code=t.cmd('echo $?').strip()
    r.add('USB flags and FAT entries',result.strip()=='usbflags: 14 checks, 0 failed' and code=='0',result.strip())
    source=base+'.bin';marker=base+'.mark';script=base+'.sh'
    put(source,pattern(196608))
    for command in ['cp','mv','sum']:
        src=source
        target='/usb/RV20'+command.upper()+'.BIN'
        if command!='sum':
            t.cmd('test -e '+target);assert t.cmd('echo $?').strip()=='1',target
            usb.append(target)
        if command=='mv':
            src=base+'mv.bin';put(src,pattern(196608))
        text=command+' '+src+('' if command=='sum' else ' '+target)+'\necho BAD > '+marker+'\n'
        if script in paths:
            assert http_request('PUT',script,text.encode())[0] in (201,204)
        else:put(script,text.encode())
        t.cmd('test -e '+marker);assert t.cmd('echo $?').strip()=='1'
        t.send('sh '+script+'\r\n');time.sleep(.25)
        started=time.monotonic();t.send('\x03');output=t.read_until(Telnet.PROMPT,8)
        elapsed=time.monotonic()-started;status=t.cmd('echo $?').strip()
        t.cmd('test -e '+marker);missing=t.cmd('echo $?').strip()=='1'
        t.cmd('test -e '+src);kept=t.cmd('echo $?').strip()=='0'
        copied = None
        if command != 'sum':
            listing = t.cmd('ls '+target)
            match = re.search(r' (\d+)\s*$',listing)
            copied = int(match[1]) if match else 0
        partial = copied is None or 0 < copied < 196608
        r.add(command+' cancels script',status=='130' and missing and kept and partial and elapsed<2,
              f'status {status}; {elapsed:.3f} s; next command skipped={missing}, source retained={kept}; partial bytes={copied}; {output.strip()}')
    # Query capacity/listing and normal writes through the real CH376S.
    listing=t.cmd('ls /usb',15);df=t.cmd('df',10)
    r.add('USB directory and capacity','badapple.nnv' in listing and '/usb' in df and not re.search(r'^/usb\s+-',df,re.M),
          df.strip().replace('\r\n',' | '))
    # The existing sharing service is the DHCP peer; it remains running.
    configured=t.cmd('ifconfig')
    lease=t.cmd('dhcp -t 8',12);shown=t.cmd('ifconfig')
    r.add('DHCP real peer', 'dhcp bound' in shown and '198.18.0.2/30' in shown and 'lease' in lease,
          (lease+shown).strip().replace('\r\n',' | '))
    t.cmd('ifconfig eth0 198.18.0.2/30 gw 0.0.0.0 dns 0.0.0.0')
    r.add('static network restored','dhcp off' in t.cmd('ifconfig'))
    # Keep repeatedly creating/ending children while scanning task statistics.
    for _ in range(30):
        t.cmd('sleep 0 &');t.cmd('cat /proc/stacks');t.cmd('wait')
    r.add('task statistics churn',not t.cmd('cat /proc/crash').strip())
    for path in paths:t.cmd('rm '+path,10)
    paths=[]
    for path in usb:t.cmd('rm '+path,10)
    usb=[]
    clean_idle();after=t.cmd('free')
    r.add('targeted heap reclaimed',before==after,after.strip().replace('\r\n',' | '))
    r.add('targeted no faults',not any(re.search('PANIC|HardFault|stack overflow',line) for line in s.lines[:]))
finally:
    try:
        t.send('\x03');t.read_until(Telnet.PROMPT,2)
    except Exception:pass
    for path in paths+usb:
        try:t.cmd('rm '+path,10)
        except Exception:pass
    try:t.cmd('ifconfig eth0 198.18.0.2/30 gw 0.0.0.0 dns 0.0.0.0')
    except Exception:pass
    t.send('exit\r\n');t.close();s.close()
    (out/'targeted-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
