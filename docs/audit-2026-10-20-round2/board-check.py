import json, re, struct, time, traceback
from pathlib import Path
from console import Serial
from nnupdate import Direct
from nntest import (Telnet, Report, request, pattern, http_request, m6_tests,
                    xip_tests, nnv_tests, efficiency_tests, input_tests, binary_tests)
ns = Direct()
r = Report()
s = Serial(log='build/audit-2026-10-20-round2/board-serial.log')
try:
    expected = pattern(131072)
    data, elapsed = request(b'T', 1, len(expected), expect=len(expected))
    r.add('network TX', data == expected, f'{len(data)} bytes, {len(data)/elapsed/1024:.0f} KiB/s')
    data, elapsed = request(b'R', 1, len(expected), expected, 12)
    fields = struct.unpack('>III', data)
    r.add('network RX', fields[0] == len(expected) and fields[1] == 0, str(fields))
    demo = request(b'D', 4, 1000)[0].decode()
    late = re.search(r'worst late (-?\d+) ms', demo)
    hogs = re.search(r'hog_a cpu (\d+) ms loops \d+, hog_b cpu (\d+) ms', demo)
    r.add('preemption', late is not None and int(late[1]) <= 2, demo.strip())
    r.add('round robin', hogs is not None and min(int(hogs[1]), int(hogs[2])) >= 400, demo.strip())
    for name, suite in [('SDK', m6_tests), ('XIP', xip_tests), ('video/audio', nnv_tests),
                        ('USB concurrency', efficiency_tests),
                        ('keyboard/mouse/remote', lambda a,b,c: input_tests(a,b,c,24461)),
                        ('binary scripts/LCD', lambda a,b,c: binary_tests(a,c))]:
        print('RUN', name, flush=True)
        try:
            suite(ns, s, r)
        except Exception as exc:
            traceback.print_exc()
            r.add(name, False, repr(exc))
    t = Telnet(ns); t.read_until(Telnet.PROMPT)
    for _ in range(20):
        if ' diag ' not in t.cmd('ps'): break
        time.sleep(.1)
    print('FINAL FREE:', t.cmd('free'), flush=True)
    print('FINAL STACKS:', t.cmd('ps'), flush=True)
    print('FINAL XIP:', t.cmd('cat /proc/xip'), flush=True)
    print('FAULT:', t.cmd('cat /proc/crash'), flush=True)
    t.send('exit\r\n'); t.wait_closed(); t.close()
    status = request(b'S')[0].decode()
    print('FINAL STATUS:', status, flush=True)
    r.add('no board faults', not any(re.search(r'HardFault|PANIC|stack overflow', l) for l in s.lines[:]))
finally:
    s.close()
    Path('build/audit-2026-10-20-round2/board-results.json').write_text(json.dumps(r.rows, indent=2))
print('TOTAL', len(r.rows), 'PASS', sum(bool(ok) for _,ok,_ in r.rows), flush=True)
raise SystemExit(0 if r.ok else 1)
