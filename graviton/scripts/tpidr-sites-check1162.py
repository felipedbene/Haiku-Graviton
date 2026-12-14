#!/usr/bin/env python3
"""tpidr-sites-check1162 -- offline check of the arm64 thread pointer patch sites.

DeBeOS issue 1162 moves the current Thread* to TPIDR_EL2 on a VHE host by
rewriting every recorded "mrs/msr Xt, TPIDR_EL1" (headers/private/kernel/arch/
arm64/arch_tpidr.h). A TPIDR_EL1 access that is NOT recorded would keep reading
the guest's register on metal, so this checks, for each ELF image given:
  1. every record in the arm64_tpidr_sites section points at an MRS/MSR of
     TPIDR_EL1 (what the patcher accepts);
  2. every MRS/MSR of TPIDR_EL1 in the image's code is recorded, except in the
     kernel's own known raw accesses (KERNEL_ALLOW: the patcher's TPIDR_EL1 = 0
     writes and the arm64_hyp conduit's raw read-back) and in functions given
     with --allow <function>. Names are demangled, so --allow takes the plain
     function name (read_cpu_state), the qualified name or a prefix of either;
     the mangled name works too;
  3. for an add-on, arm64_tpidr_sites_begin/_end bracket the whole section.

usage: tpidr-sites-check1162.py [--tools <prefix>] [--allow <func>]... <elf>...
exit status 0 = all images pass.
"""
import argparse, re, struct, subprocess, sys

MASK = ~0x1f & 0xffffffff
EL1 = {0xd538d080: "mrs", 0xd518d080: "msr"}
# Raw TPIDR_EL1 accesses the kernel image has on purpose (arch_tpidr.cpp,
# arch_hyp.cpp). Applied to the kernel only, i.e. the image that defines the
# kernel site table.
KERNEL_ALLOW = ["arm64_tpidr_patch_kernel", "read_cpu_state"]


def allowed_func(func, allow):
    # func is the demangled name, e.g. "read_cpu_state(void*, int)".
    base = func.split("(")[0]
    short = base.split("::")[-1]
    return any(n.startswith(a) for a in allow for n in (func, base, short))


def run(cmd):
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def sections(tools, path):
    out = {}
    for line in run([tools + "readelf", "-W", "-S", path]).splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)", line)
        if m:
            out[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16))
    return out


def symbols(tools, path):
    out = {}
    for line in run([tools + "readelf", "-W", "--dyn-syms", "-s", path]).splitlines():
        f = line.split()
        if len(f) >= 8 and f[0].endswith(":") and f[1] != "Value":
            out[f[7].split("@")[0]] = int(f[1], 16)
    return out


_MANGLED = {}


def mangled(tools, func):
    # Only needed for a mangled --allow; maps a demangled function back to its
    # symbol through the cache filled by check().
    return _MANGLED.get(func, func)


def fill_mangled(tools, path):
    raw = run([tools + "nm", path]).splitlines()
    dem = run([tools + "nm", "-C", path]).splitlines()
    for r, d in zip(raw, dem):
        r, d = r.split(" ", 2), d.split(" ", 2)
        if len(r) == 3 and len(d) == 3:
            _MANGLED[d[2]] = r[2]


def check(tools, path, allow):
    errors = []
    if any(a.startswith("_Z") for a in allow):
        fill_mangled(tools, path)
    data = open(path, "rb").read()
    secs = sections(tools, path)
    sites = set()
    if "arm64_tpidr_sites" in secs:
        addr, off, size = secs["arm64_tpidr_sites"]
        for i in range(0, size, 4):
            rel, = struct.unpack_from("<i", data, off + i)
            sites.add(addr + i + rel)
    # every instruction in the code, with the function it belongs to
    func = None
    found = {}
    for line in run([tools + "objdump", "-d", "-C", "--no-show-raw-insn",
                     path]).splitlines():
        m = re.match(r"^([0-9a-f]+) <(.+)>:$", line)
        if m:
            func = m.group(2)
            continue
        m = re.match(r"^\s*([0-9a-f]+):\s+(mrs|msr)\s+(.*)$", line)
        if m and "tpidr_el1" in m.group(3).lower():
            found[int(m.group(1), 16)] = (func, m.group(2) + " " + m.group(3))
    # map an address to its file offset through the section table
    def word_at(va):
        for name, (a, o, s) in secs.items():
            if a <= va < a + s and a != 0:
                return struct.unpack_from("<I", data, o + va - a)[0]
        return None
    for va in sorted(sites):
        w = word_at(va)
        if w is None or (w & MASK) not in EL1:
            errors.append("record -> %#x is not an MRS/MSR of TPIDR_EL1 (%s)"
                          % (va, "unmapped" if w is None else "%#010x" % w))
    syms = symbols(tools, path)
    if "__arm64_kernel_tpidr_sites_begin" in syms:
        allow = allow + KERNEL_ALLOW
    raw_allow = [a for a in allow if a.startswith("_Z")]
    unrecorded = [(va, f, i) for va, (f, i) in found.items()
                  if va not in sites and not allowed_func(f, allow)
                  and not any(mangled(tools, f).startswith(a) for a in raw_allow)]
    for va, f, i in unrecorded:
        errors.append("unrecorded %s at %#x in %s" % (i, va, f))
    if "arm64_tpidr_sites_begin" in syms:
        addr, off, size = secs.get("arm64_tpidr_sites", (None, 0, 0))
        b, e = syms["arm64_tpidr_sites_begin"], syms["arm64_tpidr_sites_end"]
        if found and (b != addr or e != addr + size):
            errors.append("labels [%#x, %#x) do not bracket the section [%#x, %#x)"
                          % (b, e, addr or 0, (addr or 0) + size))
    elif found and "__arm64_kernel_tpidr_sites_begin" not in syms:
        errors.append("TPIDR_EL1 accesses but no arm64_tpidr_sites_begin/_end labels")
    allowed = len(found) - len([1 for va in found if va in sites]) - len(unrecorded)
    print("%s: %d records, %d TPIDR_EL1 accesses, %d allowed, %s"
          % (path, len(sites), len(found), allowed, "FAIL" if errors else "PASS"))
    for e in errors:
        print("  " + e)
    return not errors


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--tools", default="aarch64-unknown-haiku-")
    p.add_argument("--allow", action="append", default=[])
    p.add_argument("images", nargs="+")
    a = p.parse_args()
    ok = all([check(a.tools, i, a.allow) for i in a.images])
    sys.exit(0 if ok else 1)


main()
