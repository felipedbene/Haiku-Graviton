# #1303 hunt: KDL captures of the stall

c9g.large `i-02c1fd09e93c70ab1` (terminated), 2026-12-18, canonical image with
the kernel and bfs of each arm repacked into the system package.

- `kdl-trunk.txt`: trunk `7a256e499b` (kernel sha256 `35d30806...`, bfs `ad4b0872...`).
- `kdl-pr1292-head.txt`: PR #1292 head `01b61518f1` (kernel `3f168d9a...`, bfs `b61fb1ea...`).

Each file is the serial console from the reproducer's KDL entry (10 s into a
stalled `write()`) to `continue`, captured by `graviton/scripts/haiku-kdl-continue`
with the commands `page_writer_quota; vnodes 3 | grep {BUSY}; STACKS`.

Reproduce (on the box, as root, in a directory on the boot volume):

    cc -O2 -Wall -o pwjournal1303 pwjournal1303.c -lpthread
    ./pwjournal1303 . 15 2048 8 8 10 0 1    # 2 GiB appends, 8 MiB writes, stall > 8 s, KDL at 10 s

and on the host, before starting it:

    graviton/scripts/haiku-kdl-continue <iid> serial.log 7000 "page_writer_quota;vnodes 3 | grep {BUSY};STACKS"

Drop the KDL argument (`... 8 8 0 0 1`) to only time the stall. Run the
reproducer detached from the SSM command (`nohup sh -c ... &`), so that the
SSM agent is not one more journal writer.
