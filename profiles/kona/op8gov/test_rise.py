# SPDX-License-Identifier: MIT
from pathlib import Path
import subprocess
import tempfile
here=Path(__file__).resolve().parent
s=(here/"op8gov.c").read_text()
with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    (root/'listener.inc').write_text(s[s.index('static VOID OnDemand('):s.index('typedef struct {',s.index('static VOID OnDemand('))])
    (root/'governor.inc').write_text(s[s.index('static VOID Governor(PVOID ctx)'):s.index('static void Unmap(void)')])
    exe=root/'test'
    subprocess.run(['clang','-O1','-Wall','-Wextra','-Werror','-std=c11','-fsanitize=address,undefined',
                    '-I'+str(root),str(here/'test_rise.c'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
