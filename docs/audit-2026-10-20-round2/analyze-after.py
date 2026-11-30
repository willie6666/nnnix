from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json,subprocess,time
out=Path('build/audit-2026-10-20-round2');logs=out/'analyzer-after';logs.mkdir(exist_ok=True)
files=[p for folder in ['arch/nuc140','boot','kernel','drivers','fs','net','lib','user','bin','sdk/examples'] for p in Path(folder).glob('*.c') if str(p)!='bin/main.c']
flags=['clang','--analyze','--target=arm-none-eabi','-mcpu=cortex-m0','-mthumb','-std=c11','-ffreestanding','-fno-builtin','-DLFS_CONFIG=lfs_port.h','-DLFS_NAME_MAX=31','-Ifs','-Ithird_party/littlefs','-Isdk/include','-Ilib','-DNNNIX_VERSION="audit"','-Xanalyzer','-analyzer-output=text','-o','/dev/null']
def analyze(path):
    p=subprocess.run(flags+[str(path)],text=True,capture_output=True)
    text=p.stdout+p.stderr;(logs/(str(path).replace('/','_')+'.log')).write_text(text)
    return {'file':str(path),'exit':p.returncode,'warnings':text.count('warning:'),'errors':text.count('error:')}
rows=list(ThreadPoolExecutor(max_workers=4).map(analyze,files))
(out/'analyzer-after.json').write_text(json.dumps(rows,indent=2))
print(json.dumps({'files':len(rows),'warnings':sum(r['warnings'] for r in rows),'errors':sum(r['errors'] for r in rows),'diagnostics':[r for r in rows if r['warnings'] or r['exit']]},indent=2))
