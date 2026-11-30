import json,re,socket,struct,time
from pathlib import Path
from http.client import HTTPConnection
from console import Serial
from nnupdate import Direct
from nntest import Telnet,Report

out=Path('build/font-2026-10-20');host='192.168.2.214';r=Report();s=Serial(log=out/'extra-serial.log');t=None
probe='/bin/.font-reuse';raw='/home/.font-extra.raw'
def connect():
 global t
 t=Telnet(Direct(),host=host);t.read_until(Telnet.PROMPT)
def http(method,path,data=None):
 c=HTTPConnection(host,8080,timeout=30)
 try:c.request(method,path,body=data);a=c.getresponse();return a.status,a.read()
 finally:c.close()
def idle():
 for _ in range(40):
  a=t.cmd('ps')
  if ' httpd ' not in a and ' diag ' not in a:return
  time.sleep(.05)
def board(mask):
 with socket.create_connection((host,5000),timeout=5) as c:
  c.sendall(struct.pack('>cBI',b'J',4,0x10000|mask));c.shutdown(socket.SHUT_WR)
  while c.recv(4096):pass
 time.sleep(.16)
try:
 connect();idle();baseline=t.cmd('free')
 assert http('GET',probe)[0]==404 and http('GET',raw)[0]==404
 assert http('PUT',probe,(out/'build/reuse.nxe').read_bytes())[0]==201
 idle();a=t.cmd(probe,30);status=t.cmd('echo $?').strip()
 r.add('separate executable uses archive and two USB font handles',status=='0' and 'reuse: OK' in a,a.strip())
 idle();r.add('reuse heap restored',t.cmd('free')==baseline)
 a=t.cmd('fontdemo -t 1 -o '+raw+' /home/wqy12.nnf Z',20);status=t.cmd('echo $?').strip()
 r.add('missing glyph substitutes fallback',status=='0' and 'missing 1,' in a,a.strip())
 status,data=http('GET',raw)
 font=Path('build/fonts/wqy12-demo.nnf').read_bytes();count=int.from_bytes(font[8:12],'little')
 codes=struct.unpack_from('<'+'I'*count,font,24);index=codes.index(ord('?'))
 bits=font[24+count*4+index*19+1:24+count*4+index*19+19];expected=bytearray(1024)
 for y in range(12):
  for x in range(12):
   if bits[(y*12+x)//8]>>(7-(y*12+x)%8)&1:expected[y//8*128+x]|=1<<(y%8)
 r.add('fallback pixels exact',status==200 and data==expected)
 t.cmd('rm '+probe+' '+raw);idle();r.add('fallback heap restored',t.cmd('free')==baseline)
 mark=len(s.lines);t.send('launch fontdemo\r\n');assert t.wait_closed(5);t.close();t=None
 assert s.wait_for('30503 glyphs, missing 0, frame 5051a5c7',20,mark) is not None
 board(0x200);board(0)
 r.add('SW_INT stops full-font standalone',s.wait_for(r'launch: exit 130$',5,mark) is not None)
 connect();idle();r.add('SW_INT heap restored',t.cmd('free')==baseline)
 r.add('no crash',not t.cmd('cat /proc/crash').strip())
 (out/'extra-stacks.txt').write_text(t.cmd('cat /proc/stacks'))
 r.add('no UART faults',not any(re.search('PANIC|HardFault|stack overflow',line) for line in s.lines))
finally:
 if t:t.send('exit\r\n');t.wait_closed();t.close()
 s.close();(out/'extra-results.json').write_text(json.dumps(r.rows,indent=2))
print('TOTAL',len(r.rows),'PASS',sum(bool(ok) for _,ok,_ in r.rows),flush=True)
raise SystemExit(0 if r.ok else 1)
