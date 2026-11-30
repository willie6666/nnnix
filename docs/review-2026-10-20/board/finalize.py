import sys,time,json,re,zlib,hashlib
from pathlib import Path
from console import Serial
from nntest import Namespace,Telnet,request,http_request,pattern,idle_httpd
out=Path('build/board-review-2026-10-20');ns=Namespace('eth1');ns.direct=True
restored=[]
for item in json.loads((out/'fixture-manifest.json').read_text()):
    status,body=http_request('GET',item['path'])
    if item['status']==200:
        original=(out/'fixtures'/item['backup']).read_bytes()
        if status!=200 or body!=original:
            assert http_request('PUT',item['path'],original)[0] in (201,204)
            restored.append(item['path'])
        assert http_request('GET',item['path'])==(200,original)
    elif status==200:
        t=Telnet(ns);t.read_until(Telnet.PROMPT);t.cmd('rm '+item['path']);t.send('exit\r\n');t.wait_closed();t.close()
    else:assert status==404
print('fixture originals restored/verified:',restored,flush=True)
(out/'fixture-restoration.json').write_text(json.dumps({'restored':restored,'verified':True},indent=2))
# Stage the exact same candidate using the new kernel and restart through LDROM.
image=Path('build/nnnix.bin').read_bytes();assert zlib.crc32(image)==0xffe12e25
path='/home/.review-20261020.bin';assert http_request('GET',path)[0]==404
serial=Serial(log=out/'self-update-serial.log');t=None
try:
    assert http_request('PUT',path,image)[0]==201
    t=Telnet(ns);t.read_until(Telnet.PROMPT);mark=len(serial.lines);started=time.monotonic()
    t.send('fwupdate '+path+'\r\n');t.read_until('restarting through the bootloader',60);t.close();t=None
    same=serial.wait_for(r'boot: update already in APROM',45,mark)
    up=serial.wait_for(r'telnetd: listening',30,same or mark)
    assert same is not None and up is not None,'same-image self-update failed'
    t=Telnet(ns);t.read_until(Telnet.PROMPT)
    info=t.cmd('fwupdate');assert 'installed, 105800 bytes, crc ffe12e25' in info
    print('new-kernel self-update:',round(time.monotonic()-started,2),'s;',info.strip().replace('\r\n',' | '),flush=True)
    t.cmd('rm '+path);t.send('exit\r\n');t.wait_closed();t.close();t=None
    samples=[];expected=pattern(131072)
    for _ in range(3):
        data,elapsed=request(b'T',1,len(expected),expect=len(expected))
        assert data==expected
        samples.append(round(len(data)/elapsed/1024,2))
    status=request(b'S')[0].decode();print('final network TX KiB/s:',samples,flush=True)
    print(status,flush=True)
    t=Telnet(ns);t.read_until(Telnet.PROMPT)
    idle_httpd(t)
    for _ in range(30):
        if ' diag ' not in t.cmd('ps'):break
        time.sleep(.1)
    final={c:t.cmd(c,10) for c in ['uname','fwupdate','free','ifconfig','sysctl','ls /home','ls /usb','ls /etc','cat /proc/crash','cat /proc/stacks','ps']}
    before=json.loads((out/'before.json').read_text())
    assert final['ls /home']==before['ls /home'],'home listing changed'
    assert final['ls /usb']==before['ls /usb'],'USB listing changed'
    assert final['ls /etc']==before['ls /etc'],'etc listing changed'
    assert final['sysctl']==before['sysctl'],'settings changed'
    assert final['free']==before['free'],'heap not restored'
    assert final['ifconfig']==before['ifconfig'],'network configuration changed'
    assert not final['cat /proc/crash'].strip()
    assert 'spi timeouts 0' in status and 'err 0 drop 0' in status
    t.send('exit\r\n');t.wait_closed();t.close();t=None
    assert not any(re.search('PANIC|HardFault|stack overflow',line) for line in serial.lines[:])
    final.update({'status':status,'tx_kib_s':samples,'user_listings_unchanged':True,'settings_unchanged':True,'network_unchanged':True,'heap_restored':True,'self_update_same_image':True})
    (out/'final-health.json').write_text(json.dumps(final,indent=2))
    print(json.dumps(final,indent=2),flush=True)
finally:
    if t:
        try:t.send('exit\r\n');t.wait_closed()
        except Exception:pass
        t.close()
    serial.close()
