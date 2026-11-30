import json,time,zlib
from pathlib import Path
from console import Serial
from nntest import Namespace,Telnet,http_request,idle_httpd
out=Path('build/audit-2026-10-20-round2');ns=Namespace('eth1');ns.direct=True
image=Path('build/nnnix.bin').read_bytes();assert len(image)==106476 and zlib.crc32(image)==0x526aefad
serial=Serial(log=out/'final-install-serial.log');t=Telnet(ns);t.read_until(Telnet.PROMPT)
try:
    idle_httpd(t);record=t.cmd('fwupdate');assert '18161434' in record
    path='/home/.audit-update.bin';assert http_request('GET',path)[0]==404
    assert http_request('PUT',path,image)[0]==201
    start=time.monotonic();t.send('fwupdate '+path+'\r\n');t.read_until('restarting through the bootloader',60)
    t.close();t=None
    assert serial.wait_for('boot: APROM written and verified',45) is not None
    assert serial.wait_for('telnetd: listening',30) is not None
    t=Telnet(ns);t.read_until(Telnet.PROMPT);record=t.cmd('fwupdate')
    assert '106476 bytes, crc 526aefad' in record
    t.cmd('rm '+path);idle_httpd(t)
    print(record,'installed in',round(time.monotonic()-start,2),'seconds',flush=True)
finally:
    if t:t.send('exit\r\n');t.wait_closed();t.close()
    serial.close()
