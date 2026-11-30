import json,subprocess
from pathlib import Path
out=Path('build/audit-2026-10-20-round2')
for script,result in [('launch-board','launch'),('board-check','board'),('deep-board','deep'),('extra-board','extra')]:
    with (out/(script+'.log')).open('w') as log:
        p=subprocess.run(['python3','-u',str(out/(script+'.py'))],stdout=log,stderr=subprocess.STDOUT)
    print(script,'exit',p.returncode,flush=True)
    if p.returncode:raise SystemExit(p.returncode)
    rows=json.loads((out/(result+'-results.json')).read_text())
    print(sum(bool(ok) for _,ok,_ in rows),'/',len(rows),'passed',flush=True)
