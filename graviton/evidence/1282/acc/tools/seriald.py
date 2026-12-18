#!/usr/bin/env python3
"""seriald.py IID LOG CMDFILE -- keep an EC2 serial console session to IID
open (reconnecting when it drops), append everything it prints to LOG with
\\r and escapes stripped, and send each line written to CMDFILE (the file is
read and removed every 0.5 s) followed by \\r."""
import os, re, subprocess, sys, tempfile, time, select, pty, signal
iid, logp, cmdp = sys.argv[1:4]
region = "us-east-2"
def clean(t):
    t = t.replace("\r", "")
    t = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", t)
    t = re.sub(r"\x1b[()][A-Z0-9]", "", t)
    return re.sub(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]", "", t)
log = open(logp, "a", buffering=1)
def note(s):
    log.write("\n# seriald %s %s\n" % (time.strftime("%H:%M:%S", time.gmtime()), s))
d = tempfile.mkdtemp(); key = os.path.join(d, "k")
subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", key], check=True)
while True:
    r = subprocess.run(["aws", "ec2-instance-connect", "send-serial-console-ssh-public-key",
        "--region", region, "--instance-id", iid, "--serial-port", "0",
        "--ssh-public-key", "file://" + key + ".pub"], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    if r.returncode != 0:
        note("key push failed: " + r.stderr.decode()[-300:].strip()); time.sleep(20); continue
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp("ssh", ["ssh", "-tt", "-F", "/dev/null", "-i", key,
            "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
            "-o", "ServerAliveInterval=20", "-o", "LogLevel=ERROR",
            f"{iid}.port0@serial-console.ec2-instance-connect.{region}.aws"])
    note("connected")
    pend = ""
    while True:
        if os.path.exists(cmdp):
            try:
                with open(cmdp) as f: cmds = f.read().splitlines()
                os.unlink(cmdp)
            except OSError:
                cmds = []
            for c in cmds:
                note("send: " + c)
                os.write(fd, c.encode() + b"\r"); time.sleep(0.3)
        rr, _, _ = select.select([fd], [], [], 0.5)
        if rr:
            try:
                data = os.read(fd, 65536)
            except OSError:
                data = b""
            if not data:
                break
            log.write(clean(data.decode("utf-8", "replace")))
    note("disconnected")
    try: os.kill(pid, 9); os.waitpid(pid, 0)
    except Exception: pass
    time.sleep(5)
