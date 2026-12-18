#!/bin/bash
# collect.sh <destdir>: copy the acceptance evidence (no presigned URLs) into destdir
set -e; B=$(dirname $(readlink -f $0)); D=$1; mkdir -p $D/tools $D/patches
for box in large metal; do
	O=$B/out-$box; mkdir -p $D/results-$box
	cp $O/drive.log $D/drive-$box.log
	cp $O/*.txt $D/results-$box/ 2>/dev/null; rm -f $D/results-$box/{kdl,test}-ranges.txt
	cp $O/kdl-ranges.txt $O/test-ranges.txt $D/results-$box/
	: > $D/kdl-$box.txt
	while read -r label a z; do
		echo "=== $label (serial.log bytes $a-$z)" >> $D/kdl-$box.txt
		tail -c +$((a+1)) $O/serial.log | head -c $((z-a)) | grep -av '^\s*$' | sed 's/\[[0-9;]*m//g' >> $D/kdl-$box.txt
	done < $O/kdl-ranges.txt
	grep -a -E '128[27]log: |PANIC|ASSERT|1282 watchdog|WDOG' $O/serial.log > $D/serial-marks-$box.txt || true
	$B/sum.sh $box > $D/table-$box.md
done
cp $B/drive4.sh $B/drive3.sh $B/sum.sh $B/collect.sh $B/pkg/runtest.sh $B/pkg/repack.sh $B/../tools/seriald.py $D/tools/
cp $B/pkg/SHA256 $D/kernels.sha256
cp $B/../patches/*.diff $D/patches/
