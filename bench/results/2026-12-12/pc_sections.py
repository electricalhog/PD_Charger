#!/usr/bin/env python3
"""pc_sections.py SECONDS [ELF]: sample the G474's PC (DWT PCSR) over SWD while it runs, keep samples in CCM
SRAM (the control code), and attribute each to the outermost regulator_pid_tim7_isr source line through the
inline chain (addr2line -i), bucketed by the ISR's PCP(n) checkpoints.  Also lists other CCM functions
(the AWD ISR, called functions) and the hottest lines.  Shares are of all samples, so x 50 us = us per
PID tick.  PCSR is a statistical sampler: read differences under ~0.3 % as noise."""
import bisect, collections, re, socket, subprocess, sys, time

secs = float(sys.argv[1])
ROOT = subprocess.run(['git', 'rev-parse', '--show-toplevel'], capture_output=True, text=True).stdout.strip()
elf = sys.argv[2] if len(sys.argv) > 2 else f'{ROOT}/STM32CubeIDE/final/build/EprPps/final.elf'
src = f'{ROOT}/STM32CubeIDE/final/Core/Src/regulator.c'
P = 6674
ocd = subprocess.Popen(['openocd', '-c', f'gdb_port disabled; telnet_port disabled; tcl_port {P}', '-f', 'interface/stlink.cfg',
                        '-c', 'adapter serial 002F00343234510836303532', '-f', 'target/stm32g4x.cfg', '-c', 'init; log_output /dev/null'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(50):
    try:
        s = socket.create_connection(('127.0.0.1', P), timeout=5)
        break
    except OSError:
        time.sleep(0.1)


def cmd(c):
    s.sendall(c.encode() + b'\x1a')
    b = b''
    while not b.endswith(b'\x1a'):
        b += s.recv(65536)
    return b[:-1].decode()


dem = int(cmd('read_memory 0xE000EDFC 32 1').split()[0], 16)
if not dem & (1 << 24):
    cmd(f'write_memory 0xE000EDFC 32 {dem | (1 << 24):#x}')
pcs = collections.Counter()
n = 0
t0 = time.time()
while time.time() - t0 < secs:
    for x in cmd('read_memory 0xE000101C 32 1').split():   # one PCSR read (a block read walks the next registers)
        pc = int(x, 16)
        n += 1
        if pc != 0xFFFFFFFF:
            pcs[pc] += 1
ocd.terminate()

syms = []
for l in subprocess.run(['arm-none-eabi-nm', '-S', '-C', elf], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) >= 4 and p[2] in 'tTwW':
        syms.append((int(p[0], 16) & ~1, int(p[1], 16), p[3]))
syms.sort()
st = [x[0] for x in syms]


def fn(pc):
    i = bisect.bisect_right(st, pc) - 1
    return syms[i][2] if i >= 0 and pc < syms[i][0] + max(syms[i][1], 2) else f'?{pc:#x}'


ccm = {pc: c for pc, c in pcs.items() if 0x10000000 <= pc < 0x10008000}
nc = sum(ccm.values())
print(f'{n} samples, {100 * nc / n:.1f} % in CCM code')
byf = collections.Counter()
for pc, c in ccm.items():
    byf[fn(pc)] += c
print('CCM functions (% of all samples):')
for k, c in byf.most_common(14):
    print(f'  {100 * c / n:5.2f} %  {k}')

# PCP(n) line numbers in the ISR
lines = open(src).read().splitlines()
isr0 = next(i for i, l in enumerate(lines, 1) if 'regulator_pid_tim7_isr(void)' in l and 'CCM_FUNC' in l)
cps = [(i, int(m.group(1))) for i, l in enumerate(lines, 1) if i > isr0 for m in [re.search(r'\bPCP\((\d+)\);', l)] if m]
names = {}
for i, k in cps:
    # the section title: the next comment line with "--- "
    t = next((re.sub(r'\s+', ' ', lines[j].split('---')[1]).strip()[:44] for j in range(i, min(i + 6, len(lines)))
              if '---' in lines[j]), '')
    names[k] = t
isr_pcs = [pc for pc in ccm if fn(pc) == 'regulator_pid_tim7_isr']
out = subprocess.run(['arm-none-eabi-addr2line', '-i', '-e', elf] + [hex(p) for p in isr_pcs],
                     capture_output=True, text=True).stdout.splitlines()
# with -i, each address prints its inline chain innermost first; the chains are separated only by
# order, so query one by one when chain lengths differ: simpler and robust
outer = {}
for pc in isr_pcs:
    o = subprocess.run(['arm-none-eabi-addr2line', '-i', '-e', elf, hex(pc)], capture_output=True, text=True).stdout.splitlines()
    last = o[-1] if o else '?:0'
    outer[pc] = (o[0].split('/')[-1].split(' ')[0], last.split('/')[-1].split(' ')[0])
sec = collections.Counter()
hot = collections.Counter()
for pc in isr_pcs:
    inner, out_l = outer[pc]
    hot[inner] += ccm[pc]
    try:
        ln = int(out_l.split(':')[1]) if out_l.startswith('regulator.c') else 0
    except ValueError:
        ln = 0
    k = max((kk for i, kk in cps if i <= ln), default=0)
    sec[k] += ccm[pc]
print('regulator_pid_tim7_isr body by section (us per 50 us tick = % x 0.5):')
for k in sorted(sec):
    print(f'  PCP({k:2d})  {100 * sec[k] / n:5.2f} %  {50 * sec[k] / n:5.2f} us  {names.get(k, "entry")}')
print('hottest lines (innermost):')
for k, c in hot.most_common(25):
    print(f'  {100 * c / n:5.2f} %  {k}')
