import importlib.machinery, importlib.util, os, sys, hashlib
loader = importlib.machinery.SourceFileLoader("parity", sys.argv[1])
spec = importlib.util.spec_from_loader("parity", loader); m = importlib.util.module_from_spec(spec); loader.exec_module(m)
d = sys.argv[2]; n = 0; holed = 0; longest = 0
for f in sorted(os.listdir(d)):
    if not f.endswith(".hpkg"): continue
    sha, runs = m.file_scan(os.path.join(d, f)); n += 1
    # also longest run at any length, for margin: scan with min_run=64KiB
    _, small = m.file_scan(os.path.join(d, f), 1 << 16)
    lr = max([r[1] for r in small] or [0]); longest = max(longest, lr)
    if runs: holed += 1; print("RUN", f, runs)
    if small: print("  >=64KiB run:", f, small[:5])
print("scanned %d hpkg(s), %d with a run >= 1 MiB; longest run >= 64 KiB found: %d bytes" % (n, holed, longest))
