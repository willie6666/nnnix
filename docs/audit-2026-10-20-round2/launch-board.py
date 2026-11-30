import json,re,socket,time,traceback
from pathlib import Path
from console import Serial
from nntest import Namespace,Telnet,Report,request,http_request,idle_httpd,ch9350_keys
out=Path('build/audit-2026-10-20-round2');ns=Namespace('eth1');ns.direct=True
r=Report();s=Serial(log=out/'launch-serial.log');t=None;owned=[];rc=False
key='/bin/.lkeys'
probe='/bin/.lprobe';oom='/bin/.loom';bad='/home/.lbad';script='/home/.launch.sh';child='/home/.launchchild.sh'
def connect():
    global t
    t=Telnet(ns);t.read_until(Telnet.PROMPT)
def logout():
    global t
    if t:
        t.send('exit\r\n');t.wait_closed();t.close();t=None
        time.sleep(.2)
def idle():
    idle_httpd(t)
    for _ in range(30):
        if ' diag ' not in t.cmd('ps'):return
        time.sleep(.05)
def put(path,data):
    assert http_request('GET',path)[0]==404,path
    assert http_request('PUT',path,data)[0]==201,path
    owned.append(path)
def begin(command):
    global t
    mark=len(s.lines);t.send(command+'\r\n');closed=t.wait_closed(5);t.close();t=None
    assert closed,'launch shell retained'
    assert s.wait_for('launch: start',5,mark) is not None
    return mark
def finish(mark,code=0):
    at=s.wait_for(r'launch: exit '+str(code)+r'$',10,mark)
    assert at is not None,'program did not finish as expected'
    text='\n'.join(s.lines[mark:at+1]);time.sleep(.15);return text
def feed(data):request(b'J',4,len(data),data)
def board(mask):request(b'J',4,0x10000|mask);time.sleep(.16)
def view():return request(b'V')[0].decode()
try:
    connect();idle();baseline=t.cmd('free');settings=t.cmd('sysctl')
    # smoke.py already installed this fixture; no user files are overwritten.
    status,body=http_request('GET',probe)
    if status==404:put(probe,(out/'probe.nxe').read_bytes())
    else:
        assert (status,body)==(200,(out/'probe.nxe').read_bytes());owned.append(probe)
    put(oom,(out/'oom.nxe').read_bytes());put(bad,b'not an NXE')
    idle()
    for command,status in [('launch',2),('launch /no-such-game',127),('launch '+bad,1),('launch '+oom,1)]:
        text=t.cmd(command);code=t.cmd('echo $?').strip()
        r.add('failed launch retains shell: '+command,code==str(status),text.strip())
    r.add('failed launch heap rollback',t.cmd('free')==baseline)
    ordinary=t.cmd(probe+' plain token');assert t.cmd('echo $?').strip()=='0'
    r.add('ordinary program unchanged','shells=1 tty=1 argv=token' in ordinary and 'result=OK' in ordinary,ordinary.strip())
    mark=begin('launch '+probe+' plain token');text=finish(mark)
    free_a=int(re.search(r'free=(\d+)',ordinary)[1]);free_b=int(re.search(r'free=(\d+)',text)[1])
    r.add('standalone resources and argv','shells=0 tty=0 argv=token' in text and 'devices=OK' in text,text)
    r.add('1840-byte saving',free_b-free_a==1840,f'{free_a} -> {free_b}; saved {free_b-free_a}')
    closed=text.find('session 0 closed');started=text.find('launch: start')
    r.add('starts after Telnet session freed',0<=closed<started,text)
    connect();idle();r.add('ordinary exit restores heap',t.cmd('free')==baseline)
    # A 6000-byte allocation failed with a shell, succeeds after handoff.
    normal=t.cmd(probe+' large token');code=t.cmd('echo $?').strip()
    r.add('6000 bytes unavailable with shell','malloc6000=FAIL' in normal and code=='1',normal.strip())
    mark=begin('launch '+probe+' large token');text=finish(mark)
    r.add('6000 bytes usable standalone','malloc6000=OK' in text and 'result=OK' in text,text)
    connect();idle()
    mark=begin('launch '+probe+' hold token')
    assert s.wait_for('probe: devices=OK',5,mark) is not None
    udp=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);udp.settimeout(3)
    udp.sendto(b'launch-probe',('198.18.0.2',24462));echo=udp.recvfrom(64)[0];udp.close()
    r.add('standalone UDP round trip',echo==b'launch-probe')
    feed(ch9350_keys(4));feed(ch9350_keys());feed(bytes([0x57,0xab,2,1,5,0xfd,0]))
    denied=False
    try:
        c=socket.create_connection(('198.18.0.2',23),timeout=.4);c.close()
    except OSError:denied=True
    r.add('new Telnet logins suppressed',denied)
    text=finish(mark)
    r.add('keyboard and mouse standalone','keyboard=1 mouse=1' in text and 'shells=0 tty=0' in text,text)
    r.add('LCD prompt returns after game','Press Enter to\nlog in.' in view(),view())
    connect();idle();r.add('device and network allocations reclaimed',t.cmd('free')==baseline)
    # Another already-open shell stays usable, but cannot launch a second app.
    other=Telnet(ns);other.read_until(Telnet.PROMPT)
    mark=begin('launch '+probe+' spin token')
    assert s.wait_for('probe: spinning',5,mark) is not None
    text=other.cmd('launch /bin/hello');status=other.cmd('echo $?').strip()
    r.add('second launch rejected without closing shell',status=='1' and 'busy' in text.lower(),text.strip())
    other.send('exit\r\n');other.wait_closed();other.close();time.sleep(.1)
    board(0x200);board(0);text=finish(mark,130)
    r.add('SW_INT stops standalone spinning code','launch: exit 130' in text,text)
    connect();idle();r.add('forced exit restores heap',t.cmd('free')==baseline)
    # The old background job owns /dev/input until its task has fully closed.
    put(key,Path('sdk/build/keys.nxe').read_bytes());idle()
    t.cmd(key+' spin &');time.sleep(.15)
    mark=begin('launch '+probe+' plain token');text=finish(mark)
    r.add('old background input owner fully reclaimed before start','devices=OK' in text and 'result=OK' in text and 'shells=0 tty=0' in text,text)
    connect();idle();r.add('background handoff heap reclaimed',t.cmd('free')==baseline)
    # A nested script must stop all its callers when the handoff succeeds.
    put(child,('launch '+probe+' plain nested\necho BAD-child\n').encode())
    put(script,('sh '+child+'\necho BAD-parent\n').encode());idle()
    mark=begin('sh '+script);text=finish(mark)
    r.add('nested script hands off and closes all sources','argv=nested' in text and 'shells=0' in text,text)
    connect();idle();r.add('script allocations reclaimed',t.cmd('free')==baseline)
    # A launch from an always-on LCD console must not respawn its shell mid-game.
    t.cmd('sysctl console=on');logout();time.sleep(.3)
    assert 'nnnix$' in view()
    command=('launch '+probe+' spin lcd\r').encode();mark=len(s.lines)
    request(b'I',4,len(command),command)
    assert s.wait_for('probe: spinning',6,mark) is not None
    tasks=request(b'K')[0].decode()
    r.add('LCD launch suppresses console=on respawn',' nsh ' not in tasks and 'shells=0 tty=0 argv=lcd' in '\n'.join(s.lines[mark:]),tasks)
    request(b'I',4,1,b'\r');time.sleep(.2)
    r.add('Enter cannot recreate shell while running',' nsh ' not in request(b'K')[0].decode())
    board(0x200);board(0);finish(mark,130);time.sleep(.3)
    r.add('console=on restored after exit','nnnix$' in view(),view())
    connect();t.cmd('sysctl console=off');time.sleep(.2);t.cmd('sysctl console=ask');idle()
    fragmented=t.cmd('free')
    r.add('LCD handoff free bytes reclaimed',re.search(r'free (\d+) B',fragmented)[1]==re.search(r'free (\d+) B',baseline)[1],fragmented.strip())
    logout();connect();idle()
    r.add('LCD handoff coalesces after reconnect',t.cmd('free')==baseline)
    # Existing shipped games require no changes to run without a terminal.
    mark=begin('launch snake');time.sleep(.3)
    tasks=request(b'K')[0].decode();feed(ch9350_keys(0x29));feed(ch9350_keys());text=finish(mark)
    r.add('existing snake works standalone',' snake ' in tasks and ' nsh ' not in tasks,tasks)
    connect();idle()
    # Boot handoff: /etc/rc is absent on this board, checked before any write.
    t.cmd('test -e /etc/rc');assert t.cmd('echo $?').strip()=='1'
    t.cmd("printf 'launch /bin/.lprobe plain boot\\necho BAD-boot\\n' > /etc/rc");rc=True
    mark=len(s.lines);t.send('reboot\r\n');t.read_until('rebooting');t.close();t=None
    text=finish(mark)
    r.add('boot script standalone','argv=boot' in text and 'shells=0 tty=0' in text and 'BAD-boot' not in text,text)
    connect();t.cmd('rm /etc/rc');rc=False;idle()
    r.add('boot handoff heap reclaimed',t.cmd('free')==baseline)
    # Repeat from a boot script with an unbound background task holding input.
    t.cmd("echo '/bin/.lkeys spin &' > /etc/rc");rc=True
    t.cmd("printf 'launch /bin/.lprobe plain bootjobs\\n' >> /etc/rc")
    mark=len(s.lines);t.send('reboot\r\n');t.read_until('rebooting');t.close();t=None
    text=finish(mark)
    r.add('boot background input owner reclaimed','argv=bootjobs' in text and 'devices=OK' in text and 'result=OK' in text,text)
    connect();t.cmd('rm /etc/rc');rc=False;idle()
    r.add('boot background handoff heap reclaimed',t.cmd('free')==baseline)
    r.add('settings unchanged',t.cmd('sysctl')==settings)
    r.add('no crash record',not t.cmd('cat /proc/crash').strip())
    r.add('no UART faults',not any(re.search('PANIC|HardFault|stack overflow',line) for line in s.lines[:]))
finally:
    try:
        if not t:connect()
        if rc:t.cmd('rm /etc/rc')
        t.cmd('sysctl console=ask');t.cmd('sysctl console_history=512')
        for path in owned:t.cmd('rm '+path)
        idle();print('FINAL FREE:',t.cmd('free'),flush=True)
        logout()
    except Exception:traceback.print_exc()
    s.close();(out/'launch-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
