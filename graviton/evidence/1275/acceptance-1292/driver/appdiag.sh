# appdiag.sh BS COUNT RUNS -- (on the box) dd appends with memory/thread samples and the page writer's quota counters from the syslog
D=/boot/home/t1275; BS=$1; CNT=$2; RUNS=${3:-3}; L=/var/log/syslog
for k in $(seq 1 $RUNS); do
	rm -f $D/app.dat; [ -z "$NOSYNC" ] && { sync; sleep 3; }
	n0=$(wc -l < $L)
	( while true; do
		m=$(sysinfo -mem | awk 'NR==1{f=$1} NR==2{c=$2} END{printf "free %d MiB cached %d MiB", f/1048576, c/1048576}')
		t=$(ps -a | grep -E '^dd |page writer: /dev|page daemon' | tr -s ' ' | cut -d' ' -f1-8 | tr '\n' ';')
		echo "$(date +%s) $m | $t"; sleep 5; done ) > $D/samp.txt 2>&1 &
	S=$!
	r=$(dd if=/dev/zero of=$D/app.dat bs=$BS count=$CNT 2>&1 | tail -n 1)
	kill $S; wait $S 2>/dev/null
	q=$(tail -n +$((n0+1)) $L | grep -c "quota wait timed out")
	last=$(tail -n +$((n0+1)) $L | grep "quota wait timed out" | tail -n 1 | sed 's/.*proceeding over quota //')
	echo "run $k bs=$BS: $r | quota-timeout log lines $q | last $last"
	awk 'NR%6==1' $D/samp.txt | head -n 40 | sed 's/^/   /'
done
rm -f $D/app.dat
