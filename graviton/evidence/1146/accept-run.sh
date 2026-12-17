export HOME=/boot/home; cd /boot/home/t
echo "== box"; uname -v; sysinfo | grep -m1 -i "cpu"; listimage 1 | grep " bfs"; sha256sum /boot/home/config/non-packaged/add-ons/kernel/boot/bfs
echo "== checkfs before"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set|errors|^.*nodes" | tr -d '\t'
echo "== pwrite1146 300 rounds, 8 threads x 64 parts x 256 KiB"; ./pwrite1146 /boot/home/t 300 8 64 256 0 | tail -1
echo "== pwrite1146 50 rounds, 10 threads x 5 parts x 8 MiB (aws-cli part shape)"; ./pwrite1146 /boot/home/t 50 10 5 8192 0 | tail -1
echo "== pwrite1146 prealloc control, 20 rounds"; ./pwrite1146 /boot/home/t 20 8 64 256 1 | tail -1
echo "== #1254 A/B: aws s3 cp (CRT) x 100 under dirty-page pressure"; N=25 sh cploop-pressure.sh 2>&1 | grep -E "copies damaged|zero runs"
sync
echo "== checkfs after"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set|errors|^.*nodes" | tr -d '\t'
echo ACC-DONE
