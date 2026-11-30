import json,re,socket,threading,time
from pathlib import Path
from console import Serial
from nntest import Namespace,Telnet,Report,request,http_request,idle_httpd
out=Path('build/audit-2026-10-20-round2');ns=Namespace('eth1');ns.direct=True
r=Report();serial=Serial(log=out/'audit-serial.log');t=None;owned=False;peer=None;server=None
path='/bin/.audit-probe'
def connect():
    global t
    t=Telnet(ns);t.read_until(Telnet.PROMPT)
def settle():
    idle_httpd(t)
    for _ in range(40):
        if ' diag ' not in t.cmd('ps'):break
        time.sleep(.05)
def logout():
    global t
    if t:t.send('exit\r\n');t.wait_closed();t.close();t=None
def listen():
    global server,peer
    peer=None
    server=socket.socket();server.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
    server.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,1024)
    server.bind(('198.18.0.1',24463));server.listen(1);server.settimeout(5)
    def accept():
        global peer
        peer,_=server.accept()
    threading.Thread(target=accept,daemon=True).start()
def end_peer():
    global server,peer
    if peer:peer.close();peer=None
    if server:server.close();server=None
try:
    connect();settle()
    assert http_request('GET',path)[0]==404
    assert http_request('PUT',path,(out/'audit-probe.nxe').read_bytes())[0]==201;owned=True
    settle();baseline=t.cmd('free')
    for cycle in range(3):
        text=t.cmd(path,10);status=t.cmd('echo $?').strip()
        r.add(f'null spawn/chdir and O_DIRECTORY {cycle}','arguments=OK' in text,text.strip())
        r.add(f'detached reaping under CPU load {cycle}','busy reaping=OK descendants=0' in text and status=='0',text.strip())
        settle();r.add(f'CPU load heap restored {cycle}',t.cmd('free')==baseline)
    for descendants in [False,True]:
        listen();mark=len(serial.lines)
        t.send('launch '+path+' send'+(' child' if descendants else '')+'\r\n')
        assert t.wait_closed(5);t.close();t=None
        message='audit: root leaving child' if descendants else 'audit: sending'
        assert serial.wait_for(message,6,mark) is not None
        assert peer is not None
        if descendants:
            assert serial.wait_for(r'launch: exit 0$',5,mark) is not None
            denied=False
            try:
                c=socket.create_connection(('198.18.0.2',23),timeout=.2);c.close()
            except OSError:denied=True
            r.add('logins held while descendant closes stalled TCP',denied)
            start=time.monotonic()
        else:
            time.sleep(.7);start=time.monotonic()
            request(b'J',4,0x10000|0x200);request(b'J',4,0x10000)
            at=serial.wait_for(r'launch: exit 130$',5,mark)
            elapsed=time.monotonic()-start
            r.add('SW_INT interrupts stalled TCP write',at is not None and elapsed<3.0,f'{elapsed:.3f} s')
        connect();settle();elapsed=time.monotonic()-start
        r.add('descendant cleanup completed' if descendants else 'cancelled TCP cleanup completed',elapsed<3.5,f'{elapsed:.3f} s')
        r.add('descendant heap restored' if descendants else 'cancelled TCP heap restored',t.cmd('free')==baseline,t.cmd('free').strip())
        end_peer()
    r.add('no crash record',not t.cmd('cat /proc/crash').strip())
    r.add('no UART faults',not any(re.search('PANIC|HardFault|stack overflow',line) for line in serial.lines))
finally:
    end_peer()
    if not t:connect()
    if owned:t.cmd('rm '+path)
    settle();print('FINAL FREE:',t.cmd('free'),flush=True);logout();serial.close()
    (out/'audit-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
