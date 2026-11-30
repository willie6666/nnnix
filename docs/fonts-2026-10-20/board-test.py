import hashlib,json,re,socket,struct,time
from http.client import HTTPConnection
from pathlib import Path
from console import Serial
from nnupdate import Direct
from nntest import Telnet,Report,ch9350_keys

host='192.168.2.214';out=Path('build/font-2026-10-20');r=Report()
serial=Serial(log=out/'serial.log');t=None
temporary='/home/.font-upload';frame='/home/.font.raw';bad='/home/.font-bad'
def connect():
    global t
    t=Telnet(Direct(),host=host);t.read_until(Telnet.PROMPT)
def http(method,path,data=None):
    c=HTTPConnection(host,8080,timeout=90)
    try:
        c.request(method,path,body=data);reply=c.getresponse();return reply.status,reply.read()
    finally:c.close()
def idle():
    for _ in range(40):
        text=t.cmd('ps')
        if ' httpd ' not in text and ' diag ' not in text:return
        time.sleep(.05)
def diag(cmd,length=0,payload=b''):
    with socket.create_connection((host,5000),timeout=5) as c:
        c.sendall(struct.pack('>cBI',cmd,4,length)+payload);c.shutdown(socket.SHUT_WR)
        data=b''
        while chunk:=c.recv(4096):data+=chunk
        return data
def feed(key):
    data=ch9350_keys(key);diag(b'J',len(data),data)
    data=ch9350_keys();diag(b'J',len(data),data)
def put_new(path,data):
    assert http('GET',path)[0]==404,path
    assert http('PUT',path,data)[0]==201,path
def code():return t.cmd('echo $?').strip()
try:
    connect();idle()
    before={c:t.cmd(c,10) for c in ['ifconfig','free','sysctl','ls /home','ls /usb','ls /etc','cat /etc/rc','cat /proc/crash','fwupdate']}
    (out/'before.json').write_text(json.dumps(before,indent=2))
    for path in [temporary,frame,bad,'/home/wqy12.nnf','/bin/fontdemo']:
        assert http('GET',path)[0]==404,path
    t.cmd('test -e /usb/WQY12.NNF');assert code()=='1'
    put_new('/bin/fontdemo',Path('sdk/build/fontdemo.nxe').read_bytes())
    put_new('/home/wqy12.nnf',Path('build/fonts/wqy12-demo.nnf').read_bytes())
    put_new(temporary,Path('build/fonts/WQY12.NNF').read_bytes())
    print('uploaded; copying full font to USB',flush=True)
    text=t.cmd('cp '+temporary+' /usb/WQY12.NNF',90)
    assert code()=='0',text
    t.cmd('rm '+temporary)
    text=t.cmd('sum /usb/WQY12.NNF',30)
    full=Path('build/fonts/WQY12.NNF').read_bytes()
    import zlib
    r.add('full USB font CRC',f'{zlib.crc32(full):08x}' in text.lower(),text.strip())
    idle();baseline=t.cmd('free')
    expected=(out/'expected.raw').read_bytes()
    for font in ['/home/wqy12.nnf','/usb/WQY12.NNF']:
        start=time.monotonic();text=t.cmd('fontdemo -t 1 -o '+frame+' '+font,90);status=code()
        r.add('display '+font,status=='0' and 'missing 0, frame 5051a5c7' in text,text.strip()+f' [{time.monotonic()-start:.3f}s]')
        status,data=http('GET',frame)
        r.add('reference BDF pixels '+font,status==200 and data==expected,hashlib.sha256(data).hexdigest())
        (out/('usb.raw' if font.startswith('/usb') else 'flash.raw')).write_bytes(data)
        idle();r.add('heap restored '+font,t.cmd('free')==baseline,t.cmd('free').strip())
    put_new(bad,b'not a font')
    text=t.cmd('fontdemo '+bad);r.add('bad font rejected',code()=='1' and 'fontdemo:' in text,text.strip())
    text=t.cmd('fontdemo /home/.no-font');r.add('missing font rejected',code()=='1',text.strip())
    # Foreground cancellation after the frame is visible.
    mark=len(serial.lines);t.send('fontdemo /home/wqy12.nnf\r\n');t.read_until('ends',10)
    t.send(b'\x03');t.read_until(Telnet.PROMPT,5)
    r.add('Ctrl-C releases input and LCD',code()=='130')
    idle();r.add('cancelled heap restored',t.cmd('free')==baseline)
    t.cmd('rm '+frame+' '+bad);idle()
    r.add('settings preserved',t.cmd('sysctl')==before['sysctl'])
    r.add('boot script preserved',t.cmd('cat /etc/rc')==before['cat /etc/rc'])
    r.add('firmware unchanged',t.cmd('fwupdate')==before['fwupdate'])
    r.add('no crash',not t.cmd('cat /proc/crash').strip())
    r.add('no UART faults',not any(re.search('PANIC|HardFault|stack overflow',line) for line in serial.lines))
    # Start standalone, exercise Escape, and confirm the root image is freed.
    mark=len(serial.lines);t.send('launch fontdemo /home/wqy12.nnf\r\n');assert t.wait_closed(5);t.close();t=None
    assert serial.wait_for('frame 5051a5c7; Enter/Esc',10,mark) is not None
    feed(0x29);assert serial.wait_for(r'launch: exit 0$',5,mark) is not None
    connect();idle();r.add('standalone Escape restores heap',t.cmd('free')==baseline)
    after={c:t.cmd(c,10) for c in ['ifconfig','free','sysctl','df','ls /home','ls /usb','ls /etc','cat /etc/rc','cat /proc/stacks','cat /proc/crash','fwupdate']}
    (out/'after.json').write_text(json.dumps(after,indent=2))
finally:
    if t:t.send('exit\r\n');t.wait_closed();t.close()
    serial.close();(out/'results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
