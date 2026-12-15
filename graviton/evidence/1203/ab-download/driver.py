import os, sys, time, subprocess, resource, hashlib

SRC = "s3://haiku-graviton-668984504585-us-east-2/scratch/1203-ab/src2g.bin"
EXPECT_SHA = "59a3c5a7d91b25e95bf02e26a9a00e2f0a2681b3c68fe7eb209681efc662a0ba"
OUT = "/boot/home/ab/results.tsv"
CFG = {"crt":"/boot/home/ab/cfg_crt", "classic":"/boot/home/ab/cfg_classic"}

def cpu_children():
    r = resource.getrusage(resource.RUSAGE_CHILDREN)
    return r.ru_utime, r.ru_stime

def run_one(block, client, idx, do_sha):
    dest = "/boot/home/ab/dl_%s_%s_%d.bin" % (client, block, idx)
    try:
        if os.path.exists(dest): os.remove(dest)
    except OSError: pass
    env = dict(os.environ)
    env["HOME"] = "/boot/home"
    env["AWS_CONFIG_FILE"] = CFG[client]
    env["AWS_REGION"] = "us-east-2"
    cmd = ["aws","s3","cp",SRC,dest,"--no-progress"]
    u0,s0 = cpu_children()
    t0 = time.monotonic()
    p = subprocess.run(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    t1 = time.monotonic()
    u1,s1 = cpu_children()
    wall=t1-t0; ut=u1-u0; st=s1-s0; rc=p.returncode
    size = os.path.getsize(dest) if os.path.exists(dest) else -1
    sha = ""
    if do_sha and os.path.exists(dest):
        h = hashlib.sha256()
        with open(dest,"rb") as f:
            for c in iter(lambda: f.read(1<<20), b""): h.update(c)
        sha = h.hexdigest()
    integ = "-" if sha=="" else ("SHA_OK" if sha==EXPECT_SHA else "SHA_BAD")
    try:
        if os.path.exists(dest): os.remove(dest)
    except OSError: pass
    err = ""
    if rc != 0:
        err = (p.stderr.decode("utf-8","replace").strip().replace("\t"," ").replace("\n"," "))[:300]
    line = "%s\t%s\t%d\t%.3f\t%.3f\t%.3f\t%d\t%d\t%s\t%s" % (block,client,idx,wall,ut,st,rc,size,integ,err)
    with open(OUT,"a") as f:
        f.write(line+"\n"); f.flush(); os.fsync(f.fileno())
    print(line, flush=True)

def main():
    block = sys.argv[1]
    n = int(sys.argv[2])
    clients = ["crt","classic"]
    if not os.path.exists(OUT):
        with open(OUT,"w") as f:
            f.write("block\tclient\tidx\twall_s\tuser_s\tsys_s\trc\tsize\tintegrity\terr\n")
    for i in range(1, n+1):
        seq = clients if (i % 2 == 1) else list(reversed(clients))
        for client in seq:
            run_one(block, client, i, do_sha=(i==1))

main()
