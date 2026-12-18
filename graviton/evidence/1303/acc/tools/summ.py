import glob, re, os, datetime, sys
A = os.environ['KIROCREW_SCRATCH'] + '/acc'
def serial_busy(box):
    out = []
    p = f'{A}/serial-{box}.log'
    if not os.path.exists(p): return out
    last = None
    for l in open(p, errors='replace'):
        m = re.match(r'(\d\d):(\d\d):(\d\d)\.\d+ (.*)', l)
        if not m: continue
        t = int(m[1])*3600+int(m[2])*60+int(m[3])
        if 'is busy!' in m[4]: out.append((t, 1)); last = True
        else:
            r = re.search(r'Last message repeated (\d+) times', m[4])
            if r and last: out.append((t, int(r[1])))
            elif r is None: last = False
    return out
def serial_times(box):
    out = []
    p = f'{A}/serial-{box}.log'
    if not os.path.exists(p): return out
    for l in open(p, errors='replace'):
        m = re.match(r'(\d\d):(\d\d):(\d\d)\.\d+ .*quota wait timed out', l)
        if m: out.append(int(m[1])*3600+int(m[2])*60+int(m[3]))
    return out
rows = []
for d in sorted(glob.glob(f'{A}/out-*')):
    box = os.path.basename(d)[4:]
    sbox = 'large' if box.startswith('large') else box
    q = serial_times(sbox); bz = serial_busy(sbox)
    for f in sorted(glob.glob(f'{d}/*-pwj*.txt'), key=os.path.getmtime):
        s = open(f).read()
        st = re.search(r'start (\d+)', s); en = re.search(r'end (\d+)', s)
        res = re.search(r'RESULT .*', s); stl = re.findall(r'STALL round (\d+) write \d+ .*: ([\d.]+) s', s)
        n = 0; nb = 0
        if st and en:
            a = int(st[1]) % 86400; b = int(en[1]) % 86400
            n = sum(1 for t in q if a <= t <= b)
            nb = sum(c for t, c in bz if a <= t <= b)
        rows.append((os.path.basename(f)[:-4], res[0] if res else '?', ' '.join(f'r{r}:{t}s' for r, t in stl), n, nb))
print('| run | result | stalled write | quota timeouts (serial) | "vnode is busy!" (serial, incl. repeats) |')
print('|---|---|---|---|---|')
for r in rows: print('| %s | %s | %s | %d | %d |' % r)
