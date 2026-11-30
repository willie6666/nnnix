import json,re,time,zlib
from pathlib import Path
from nntest import Namespace,Telnet,http_request,idle_httpd,request,pattern
out=Path('build/audit-2026-10-20-round2');ns=Namespace('eth1');ns.direct=True
before=json.loads((out/'before.json').read_text());restored=[]
t=Telnet(ns);t.read_until(Telnet.PROMPT)
try:
    for item in json.loads((out/'fixture-manifest.json').read_text()):
        path=item['path']
        if path=='/etc/rc':
            t.cmd('test -e /etc/rc');assert t.cmd('echo $?').strip()=='1'
            continue
        status,data=http_request('GET',path)
        if item['status']==200:
            old=(out/'fixtures'/item['backup']).read_bytes()
            if (status,data)!=(200,old):
                assert http_request('PUT',path,old)[0] in (201,204);restored.append(path)
            assert http_request('GET',path)==(200,old)
        else:assert status==404
    idle_httpd(t)
    for _ in range(30):
        if ' diag ' not in t.cmd('ps'):break
        time.sleep(.1)
    final={c:t.cmd(c,10) for c in ['uname','fwupdate','free','sysctl','ifconfig','ls /home','ls /usb','ls /etc','cat /proc/crash','cat /proc/stacks','ps']}
    for cmd in ['sysctl','ifconfig','ls /home','ls /usb','ls /etc']:assert final[cmd]==before[cmd],cmd
    assert final['free']==before['free']
    assert not final['cat /proc/crash'].strip()
    assert '106476 bytes, crc 526aefad' in final['fwupdate']
    final['restored_fixtures']=restored;final['fixture_bytes_verified']=True;final['original_rc_absent']=True
    t.send('exit\r\n');t.wait_closed();t.close();t=None
    expected=pattern(131072);samples=[]
    for _ in range(3):
        data,elapsed=request(b'T',1,len(expected),expect=len(expected));assert data==expected
        samples.append(round(len(data)/elapsed/1024,2))
    final['tx_kib_s']=samples;final['status']=request(b'S')[0].decode()
    assert 'err 0 drop 0 spi timeouts 0' in final['status'] and 'last crash:' not in final['status']
    groups=[]
    for name in ['audit','launch','board','deep','extra']:
        rows=json.loads((out/(name+'-results.json')).read_text())
        groups.append({'group':name,'total':len(rows),'passed':sum(bool(ok) for _,ok,_ in rows)})
    assert all(g['passed']==g['total'] for g in groups)
    final['groups']=groups;final['board_passed']=sum(g['passed'] for g in groups)
    final['board_total']=sum(g['total'] for g in groups)
    b=Path('build/nnnix.bin').read_bytes();assert zlib.crc32(b)==0x526aefad
    final['firmware_bytes']=len(b);final['firmware_crc32']='526aefad'
    (out/'final-health.json').write_text(json.dumps(final,indent=2))
    print(json.dumps(final,indent=2),flush=True)
finally:
    if t:t.send('exit\r\n');t.wait_closed();t.close()
