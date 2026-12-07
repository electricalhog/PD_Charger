#!/usr/bin/env python3
"""Bench campaign 2026-12-07: stability and efficiency of the PD charger (EprPps, 25.3 ohm, V_in 24.5 V).

Every `bu` call goes through bu(); every result row goes to <out>/<phase>.jsonl; raw scope captures and regulator
traces go to <out>/data/ (gitignored) gzipped, with per-capture summaries in the jsonl.  A fault stops the phase after
saving the frozen hand-over ring, the regulator status and the PD status (fault_<n>/).

Phases (run as `campaign.py PHASE [args]` from the repo root):
  steady   MODE V,V,...         steady state per PPS voltage: 5 status reads, a 100 ms trace, scope captures
  steps    MODE A:B,...         PPS step transients: trace from the request, scope on V_out
  loadstep MODE V,... MS        output-switch pulses (load off for MS ms, then back on)
  soak     MODE V MINUTES       periodic status / PD counters / ISR, a scope capture every 5 minutes
  sr       V,V,...              mode 0 with regulator_sr_enable 0 vs 1 at each voltage (efficiency)
"""
import csv, gzip, io, json, os, shutil, subprocess, sys, time

ROOT = os.getcwd()
BU = os.path.join(ROOT, 'tools/bringup/bu')
OUT = os.path.join(ROOT, 'bench/results/2026-12-07')
DATA = os.path.join(OUT, 'data')
os.makedirs(DATA, exist_ok=True)
CLEARS_FILE = os.path.join(OUT, '.fault_clears')
MAX_CLEARS = 4          # bounded fault clears for the whole campaign (user OK: a few)


class Abort(Exception):
    pass


def bu(*args, timeout=120):
    try:
        r = subprocess.run([BU, *map(str, args)], capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return {'ok': False, 'error': 'timeout %ss: %s' % (timeout, ' '.join(map(str, args)))}
    try:
        return json.loads(r.stdout)
    except json.JSONDecodeError:
        return {'ok': False, 'error': (r.stdout + r.stderr)[-400:]}


def now():
    return time.strftime('%Y-%m-%dT%H:%M:%S')


IMAGE = os.environ.get('CAMPAIGN_IMAGE', '')


def log(phase, row):
    row = {'t': now(), **({'image': IMAGE} if IMAGE else {}), **row}
    with open(os.path.join(OUT, phase + '.jsonl'), 'a') as f:
        f.write(json.dumps(row) + '\n')
    print(json.dumps(row), flush=True)


def rd(sym, n=1, t='u32'):
    d = bu('mem', 'read', sym, '--type', t, '--count', n)
    return d.get('values', [None] * n)


def wr(sym, v, t='u8'):
    return bu('mem', 'write', sym, v, '--type', t)


def status():
    d = bu('regulator', 'status')
    if not d.get('ok'):
        return {'state': 'ERR', 'error': d.get('error')}
    c = d.get('control', {})
    a = d.get('adc', {})
    keys = ['commanded_mv', 'vin_filtered_mv', 'on_time_ns', 'pulses_skipped', 'sr_enable', 'ccm_active',
            'ccm_exit_reason', 'ccm_exits', 'ccm_entries', 'pcmc_mode', 'pcmc_de_dcm', 'pcmc_de_tail_ns',
            'pcmc_de_ifl_ma', 'pcmc_de_skip_active', 'pcmc_de_skip_cycles', 'i_cmd_ma', 'i_out_filt_ma',
            'i_in_filt_ma', 'p_in_mw', 'p_out_mw', 'efficiency_board_sensors', 'fsw_khz']
    row = {'state': d['state'], 'fault': d.get('fault_source'), 'uptime_ms': d.get('uptime_ms'),
           'v_in_mv': a.get('v_in_mv'), 'v_out_mv': a.get('v_out_mv'), 'i_out_ma': a.get('i_out_ma'),
           'i_in_ma': a.get('i_in_ma'), 'reg_mode': c.get('mode')}
    row.update({k: c.get(k) for k in keys})
    return row


def isr(reset=False):
    if reset:
        wr('regulator_cyc_pid+4', 0, 'u32')
        time.sleep(2)
    v = rd('regulator_cyc_pid', 3)
    if None in v:
        return {}
    return {'isr_mean_us': round(v[2] / 16 / 170.2, 2), 'isr_max_us': round(v[1] / 170.2, 2)}


def sink():
    d = bu('sink', 'status')
    try:
        r = d['reply'][0]
    except (KeyError, IndexError, TypeError):
        return {'sink_error': str(d.get('error'))[:200]}
    return {k: r.get(k) for k in ('attached', 'contract_mv', 'contract_pps', 'contracts', 'hard_resets')}


def pd():
    d = bu('pd', 'status')
    c = d.get('counters', {})
    w = d.get('watchdog', {})
    return {'pd_hard_resets': c.get('hard_reset_count'), 'pd_contracts': c.get('contract_count'),
            'pd_wd_trips': w.get('trips'), 'pd_wd_reboots': w.get('reboots')}


def gz_move(src, name):
    if IMAGE:
        name = IMAGE + '_' + name
    dst = os.path.join(DATA, name + '.gz')
    with open(src, 'rb') as fi, gzip.open(dst, 'wb', 6) as fo:
        shutil.copyfileobj(fi, fo)
    return os.path.relpath(dst, OUT)


def trace(trigger='now', post=1900, threshold=None, then=None, wait=6.0, name='trace'):
    args = ['regulator', 'trace-arm', '--trigger', trigger, '--post', post]
    if threshold is not None:
        args += ['--threshold-mv', threshold]
    bu(*args)
    if then:
        then()
    time.sleep(wait)
    d = bu('regulator', 'trace')
    out = {'trace_state': d.get('state')}
    f = d.get('file')
    if f and os.path.exists(os.path.join(ROOT, f)) and d.get('state') == 'DONE':
        rows = list(csv.DictReader(open(os.path.join(ROOT, f))))
        v = [int(r['v_out_mv']) for r in rows]
        if v:
            m = sum(v) / len(v)
            out.update(trace_file=gz_move(os.path.join(ROOT, f), name + '.csv'), trace_n=len(v), trace_vmin=min(v),
                       trace_vmax=max(v), trace_vmean=round(m), trace_vstd=round((sum((x - m) ** 2 for x in v) / len(v)) ** .5, 1),
                       trace_ccm_frac=round(sum(1 for r in rows if r['ccm'] == '1') / len(rows), 3),
                       trace_skip_frac=round(sum(1 for r in rows if r['skipping'] == '1') / len(rows), 3))
    return out


SCOPE = {
    # switching detail: 4 channels, trigger SW1 rising, V_out AC
    'sw': [('chan', 1, '--on', '--scale', 0.5, '--offset', -2.5, '--coupling', 'DC'),
           ('chan', 2, '--on', '--scale', 10, '--offset', -10, '--coupling', 'DC'),
           ('chan', 3, '--on', '--scale', 10, '--offset', -10, '--coupling', 'DC'),
           ('chan', 4, '--on', '--scale', 0.2, '--offset', 0, '--coupling', 'AC'),
           ('timebase', '--scale', 2e-6), ('trigger', '--source', 'CH2', '--slope', 'POS', '--level', 13.2,
                                            '--coupling', 'DC', '--sweep', 'NORM')],
    # V_out ripple and low-frequency behaviour: 2 ms/div (24 ms window), auto trigger
    'ripple': [('chan', 4, '--on', '--scale', 0.1, '--offset', 0, '--coupling', 'AC'),
               ('timebase', '--scale', 2e-3), ('trigger', '--source', 'CH4', '--slope', 'POS', '--level', 0,
                                                '--coupling', 'HFReject', '--sweep', 'AUTO')],
}


def scope_setup(kind):
    bu('scope', 'acquire', '--type', 'NORM', '--mdepth', '300k' if kind == 'ripple' else 'AUTO')
    for cmd in SCOPE[kind]:
        bu('scope', *cmd)
    bu('scope', 'run')
    time.sleep(1.0)


def scope_capture(name, chans=('CH1', 'CH2', 'CH3', 'CH4'), shot=True):
    d = bu('scope', 'capture', *chans, '--raw', timeout=180)
    out = {}
    if d.get('ok') and d.get('file'):
        out['scope_file'] = gz_move(os.path.join(ROOT, d['file']), name + '.csv')
        out['scope_rate'] = d.get('sample_rate_sa_s')
        out['scope_dur_s'] = d.get('duration_s')
        for ch, v in d.get('channels', {}).items():
            out[ch] = {k: v.get(k) for k in ('min', 'max', 'mean', 'rms', 'freq_hz', 'duty_pct', 'period_jitter_s')}
            if v.get('min') is not None:
                out[ch]['pp'] = round(v['max'] - v['min'], 4)
    else:
        out['scope_error'] = str(d.get('error'))[:200]
    if shot:
        s = bu('scope', 'screenshot')
        if s.get('file'):
            dst = os.path.join(DATA, (IMAGE + '_' if IMAGE else '') + name + '.png')
            shutil.copy(os.path.join(ROOT, s['file']), dst)
            out['scope_png'] = os.path.relpath(dst, OUT)
    bu('scope', 'run')
    return out


def on_fault(phase, ctx):
    n = len([x for x in os.listdir(OUT) if x.startswith('fault_')])
    d = os.path.join(OUT, 'fault_%d' % n)
    os.makedirs(d, exist_ok=True)
    json.dump(bu('regulator', 'status'), open(os.path.join(d, 'status.json'), 'w'), indent=1)
    json.dump(bu('pd', 'status'), open(os.path.join(d, 'pd_status.json'), 'w'), indent=1)
    json.dump(bu('sink', 'status'), open(os.path.join(d, 'sink_status.json'), 'w'), indent=1)
    snap = rd('regulator_fault_snapshot', 6)
    ring = []
    for k in range(0, 576, 192):
        ring += rd('regulator_hx+%d' % (4 * k), 192)
    idx = rd('regulator_hx_index')[0]
    json.dump({'ctx': ctx, 'fault_snapshot': snap, 'hx_index': idx, 'hx': ring}, open(os.path.join(d, 'ring.json'), 'w'))
    tr = bu('regulator', 'trace')
    if tr.get('file') and os.path.exists(os.path.join(ROOT, tr['file'])):
        shutil.copy(os.path.join(ROOT, tr['file']), os.path.join(d, 'trace.csv'))
    log(phase, {'event': 'FAULT', 'dir': os.path.relpath(d, OUT), **ctx})


def clear_fault(phase):
    n = int(open(CLEARS_FILE).read()) if os.path.exists(CLEARS_FILE) else 0
    if n >= MAX_CLEARS:
        raise Abort('fault-clear budget used (%d)' % n)
    d = bu('regulator', 'clear-fault')
    open(CLEARS_FILE, 'w').write(str(n + 1))
    log(phase, {'event': 'clear-fault', 'result': d.get('result'), 'error': d.get('error'), 'n': n + 1})
    if d.get('result') != 'OK':
        raise Abort('clear-fault: %s' % d.get('result'))


def check(phase, ctx):
    s = status()
    if s['state'] == 'FAULT':
        on_fault(phase, {**ctx, 'fault': s.get('fault')})
        wr('regulator_pcmc_ccm', 0)
        clear_fault(phase)
        raise Abort('fault %s at %s' % (s.get('fault'), ctx))
    return s


def set_mode(m):
    wr('regulator_pcmc_ccm', m)


def pps(mv, timeout=8):
    d = bu('sink', 'pps', mv, '--until', 'contract', '--timeout', timeout, timeout=60)
    return d.get('ok', False)


def ensure_attached(phase):
    d = bu('sink', 'status')
    try:
        vb = d['reply'][0].get('vbus_mv') or 0
    except (KeyError, IndexError, TypeError):
        vb = 0
    if vb < 4000:
        bu('sink', 'rd', 'on')
        time.sleep(4)
    if status()['state'] == 'FAULT':
        on_fault(phase, {'where': 'ensure_attached'})
        clear_fault(phase)


# ------------------------------------------------------------------ phases

def ph_steady(mode, volts):
    ph = 'steady'
    ensure_attached(ph)
    wr('regulator_hx_frozen', 0)
    for i, v in enumerate(volts):
        set_mode(0)                      # every point reached in mode 0, then the mode under test (entry tested too)
        pps(v)
        time.sleep(2.5)
        set_mode(mode)
        time.sleep(3)
        s = check(ph, {'mode': mode, 'pps': v})
        reads = [status() for _ in range(4)]
        def avg(k):
            xs = [r[k] for r in reads if isinstance(r.get(k), (int, float))]
            return round(sum(xs) / len(xs), 1) if xs else None
        row = {'mode': mode, 'pps': v, **s, **isr(reset=True), **sink(), **pd()}
        for k in ('v_out_mv', 'i_out_ma', 'v_in_mv', 'i_in_ma', 'i_out_filt_ma', 'i_in_filt_ma', 'p_in_mw', 'p_out_mw',
                  'efficiency_board_sensors', 'on_time_ns', 'i_cmd_ma'):
            row['avg_' + k] = avg(k)
        tag = 'steady_m%d_%dmV' % (mode, v)
        row.update(trace(name=tag + '_trace'))
        scope_setup('sw')
        row['sw'] = scope_capture(tag + '_sw')
        scope_setup('ripple')
        row['ripple'] = scope_capture(tag + '_ripple', chans=('CH4',))
        check(ph, {'mode': mode, 'pps': v, 'after': 'captures'})
        log(ph, row)
    set_mode(0)


def ph_steps(mode, pairs):
    ph = 'steps'
    ensure_attached(ph)
    wr('regulator_hx_frozen', 0)
    scope_setup('sw')
    for a, b in pairs:
        set_mode(0)
        pps(a)
        time.sleep(2)
        set_mode(mode)
        time.sleep(3)
        check(ph, {'mode': mode, 'from': a, 'to': b, 'when': 'before'})
        tag = 'step_m%d_%d_%d' % (mode, a, b)
        t0 = time.time()
        out = trace(trigger='error', threshold=120, post=1900, then=lambda: pps(b), wait=1.5, name=tag + '_trace')
        time.sleep(2)
        s = check(ph, {'mode': mode, 'from': a, 'to': b, 'when': 'after'})
        row = {'mode': mode, 'from': a, 'to': b, **out, 'state': s['state'], 'v_out_mv': s.get('v_out_mv'),
               'ccm_active': s.get('ccm_active'), 'pcmc_mode': s.get('pcmc_mode'), **sink(), **pd()}
        # overshoot / undershoot against the new target, settle time to +-2 % from the trace
        f = os.path.join(OUT, out.get('trace_file', '')) if out.get('trace_file') else None
        if f and os.path.exists(f):
            rows = list(csv.DictReader(io.TextIOWrapper(gzip.open(f), 'utf-8')))
            v = [(float(r['t_ms']), int(r['v_out_mv'])) for r in rows]
            row['over_mv'] = max(x for _, x in v) - b
            row['under_mv'] = b - min(x for _, x in v)
            band = 0.02 * b
            last_out = [t for t, x in v if abs(x - b) > band]
            trg = [float(r['t_ms']) for r in rows if r.get('trigger') == '1']
            t0 = trg[0] if trg else v[0][0]
            row['trigger_ms'] = t0
            row['settle_ms_2pct'] = round(last_out[-1] - t0, 2) if last_out else 0.0
            row['over_mv'] = max(x for t, x in v if t >= t0) - b
            row['under_mv'] = b - min(x for t, x in v if t >= t0)
        log(ph, row)
    set_mode(0)


def ph_loadstep(mode, volts, ms):
    ph = 'loadstep'
    ensure_attached(ph)
    wr('regulator_hx_frozen', 0)
    for v in volts:
        set_mode(0)
        pps(v)
        time.sleep(2)
        set_mode(mode)
        time.sleep(3)
        check(ph, {'mode': mode, 'pps': v, 'when': 'before'})
        tag = 'load_m%d_%dmV_%dms' % (mode, v, ms)
        out = trace(trigger='switch', post=1500, then=lambda: bu('regulator', 'switch-pulse', ms), wait=1.0,
                    name=tag + '_trace')
        time.sleep(3)
        s = check(ph, {'mode': mode, 'pps': v, 'when': 'after'})
        row = {'mode': mode, 'pps': v, 'ms': ms, **out, 'state': s['state'], 'v_out_mv': s.get('v_out_mv'), **sink(),
               **pd()}
        log(ph, row)
    set_mode(0)


def ph_soak(mode, v, minutes):
    ph = 'soak'
    ensure_attached(ph)
    wr('regulator_hx_frozen', 0)
    set_mode(0)
    pps(v)
    time.sleep(2)
    set_mode(mode)
    time.sleep(3)
    t_end = time.time() + 60 * minutes
    k = 0
    base = {**sink(), **pd()}
    log(ph, {'mode': mode, 'pps': v, 'event': 'start', **base})
    while time.time() < t_end:
        s = check(ph, {'mode': mode, 'pps': v, 'k': k})
        row = {'mode': mode, 'pps': v, 'k': k, **s, **isr(reset=(k % 10 == 0)), **sink(), **pd()}
        if k % 10 == 0:
            tag = 'soak_m%d_%dmV_%03d' % (mode, v, k)
            row.update(trace(name=tag + '_trace'))
            scope_setup('sw')
            row['sw'] = scope_capture(tag + '_sw', shot=(k % 30 == 0))
        log(ph, row)
        k += 1
        time.sleep(20)
    log(ph, {'mode': mode, 'pps': v, 'event': 'end', **sink(), **pd()})
    set_mode(0)


def ph_sr(volts):
    ph = 'sr'
    ensure_attached(ph)
    wr('regulator_hx_frozen', 0)
    set_mode(0)
    try:
        for v in volts:
            for sr in (0, 1, 0):
                wr('regulator_sr_enable', sr)
                pps(v)
                time.sleep(4)
                check(ph, {'pps': v, 'sr': sr})
                reads = [status() for _ in range(5)]
                def avg(k):
                    xs = [r[k] for r in reads if isinstance(r.get(k), (int, float))]
                    return round(sum(xs) / len(xs), 1) if xs else None
                row = {'pps': v, 'sr': sr, 'state': reads[-1]['state'], 'ccm_active': reads[-1].get('ccm_active')}
                for k in ('v_out_mv', 'i_out_ma', 'v_in_mv', 'i_in_ma', 'i_out_filt_ma', 'i_in_filt_ma', 'p_in_mw',
                          'p_out_mw', 'efficiency_board_sensors', 'on_time_ns'):
                    row['avg_' + k] = avg(k)
                tag = 'sr%d_%dmV' % (sr, v)
                scope_setup('sw')
                row['sw'] = scope_capture(tag + '_sw', shot=True)
                log(ph, row)
    finally:
        wr('regulator_sr_enable', 0)


if __name__ == '__main__':
    p = sys.argv[1]
    try:
        if p == 'steady':
            ph_steady(int(sys.argv[2]), [int(x) for x in sys.argv[3].split(',')])
        elif p == 'steps':
            ph_steps(int(sys.argv[2]), [tuple(int(y) for y in x.split(':')) for x in sys.argv[3].split(',')])
        elif p == 'loadstep':
            ph_loadstep(int(sys.argv[2]), [int(x) for x in sys.argv[3].split(',')], int(sys.argv[4]))
        elif p == 'soak':
            ph_soak(int(sys.argv[2]), int(sys.argv[3]), float(sys.argv[4]))
        elif p == 'sr':
            ph_sr([int(x) for x in sys.argv[2].split(',')])
        print('PHASE DONE', p)
    except Abort as e:
        log(p, {'event': 'ABORT', 'why': str(e)})
        print('PHASE ABORT', e)
        sys.exit(2)
