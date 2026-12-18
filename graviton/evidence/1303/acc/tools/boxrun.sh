# TOK=<id> CMD=<command>: start CMD detached from the SSM command (so the agent is not one more journal writer); output in out/$TOK.txt, "DONE rc=N" at the end.
export HOME=/boot/home; cd /boot/home/t1303; mkdir -p out d
[ -e out/$TOK.txt ] && { echo "already started $TOK"; exit 0; }
{ echo "arm $(cat arm.txt) kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16) bfs $(sha256sum /boot/system/add-ons/kernel/file_systems/bfs | cut -c1-16) start $(date +%s) cmd: $CMD"; } > out/$TOK.txt
nohup sh -c "cd /boot/home/t1303; $CMD >> out/$TOK.txt 2>&1; echo \"DONE rc=\$? end \$(date +%s)\" >> out/$TOK.txt" > /dev/null 2>&1 &
echo started $TOK
