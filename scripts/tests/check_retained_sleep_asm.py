"""Check the actual arm64 instructions emitted by the Darwin assembler."""
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2]/'package/MarbleCpuSleep.c').read_text()
instructions = re.findall(r'__asm__ volatile\("([^"]+)"', source)
with tempfile.TemporaryDirectory() as tmp:
    obj = Path(tmp)/'sleep.o'
    assembly = '\n'.join(instructions).replace('%0', 'x8').replace('%1', 'x9')
    assembly = assembly.replace(r'\n\t', '\n\t')
    subprocess.run(['xcrun','clang','-arch','arm64','-x','assembler','-c','-','-o',obj],
                   input=assembly, text=True, check=True)
    listing = subprocess.check_output(['xcrun','otool','-tv',obj], text=True).lower()
    for name in ('cntfrq_el0','cntv_cval_el0','wfi','sev'):
        assert name in listing, listing
    assert listing.count('cntv_ctl_el0') == 4, listing
    assert listing.count('isb') == 4, listing
print('PASS: physical frequency, virtual timer, barriers and idle instructions')
