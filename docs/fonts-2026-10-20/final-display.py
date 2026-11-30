import hashlib,json,re,socket,struct,time,zlib
from pathlib import Path
from http.client import HTTPConnection
from console import Serial
from nnupdate import Direct
from nntest import Telnet
host='192.168.2.214';out=Path('build/font-2026-10-20');s=Serial(log=out/'final-display-serial.log');t=None
def diag(cmd):
 with socket.create_connection((host,5000),timeout=5) as c:
  c.sendall(struct.pack('>cBI',cmd,4,0));c.shutdown(socket.SHUT_WR);data=b''
  while b:=c.recv(4096):data+=b
  return data.decode()
try:
 t=Telnet(Direct(),host=host);t.read_until(Telnet.PROMPT)
 before=json.loads((out/'before.json').read_text())
 for cmd in ['sysctl','cat /etc/rc','fwupdate']:
  assert t.cmd(cmd)==before[cmd],cmd
 t.cmd('test -e /home/.font-upload');assert t.cmd('echo $?').strip()=='1'
 t.cmd('test -e /home/.font.raw');assert t.cmd('echo $?').strip()=='1'
 t.cmd('test -e /home/.font-extra.raw');assert t.cmd('echo $?').strip()=='1'
 c=HTTPConnection(host,8080,timeout=10);c.request('GET','/bin/fontdemo');a=c.getresponse();data=a.read();c.close()
 assert a.status==200 and data==Path('sdk/build/fontdemo.nxe').read_bytes()
 for _ in range(30):
  if ' httpd ' not in t.cmd('ps'):break
  time.sleep(.05)
 settings=t.cmd('sysctl');free=t.cmd('free');network=t.cmd('ifconfig')
 assert free==before['free'];assert not t.cmd('cat /proc/crash').strip()
 mark=len(s.lines);t.send('launch fontdemo\r\n');assert t.wait_closed(5);t.close();t=None
 assert s.wait_for('30503 glyphs, missing 0, frame 5051a5c7',20,mark) is not None
 tasks=diag(b'K');status=diag(b'S')
 assert ' fontdemo ' in tasks and ' nsh ' not in tasks
 assert not any(re.search('PANIC|HardFault|stack overflow',x) for x in s.lines)
 firmware=Path('build/nnnix.bin').read_bytes();assert zlib.crc32(firmware)==0x526aefad
 final={'network':network,'settings':settings,'heap_before_display':free,'tasks_with_diagnostic':tasks,
        'status_with_diagnostic':status,'lcd':'fontdemo running standalone; Enter/Escape/SW_INT exits',
        'firmware_bytes':len(firmware),'firmware_crc32':'526aefad',
        'demo_nxe_bytes':len(data),'demo_nxe_sha256':hashlib.sha256(data).hexdigest(),
        'frame_fnv1a':'5051a5c7','board_cases_passed':26}
 (out/'final-display.json').write_text(json.dumps(final,indent=2)+'\n')
 print(json.dumps(final,indent=2),flush=True)
finally:
 if t:t.send('exit\r\n');t.wait_closed();t.close()
 s.close()
