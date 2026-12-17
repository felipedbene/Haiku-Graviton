export HOME=/boot/home; cd /boot/home/t
pkgman install -y aws_cli > /boot/home/pkgman-aws.log 2>&1; tail -1 /boot/home/pkgman-aws.log
command -v aws || { echo "no aws"; exit 1; }
aws --version
echo "== bfs"; listimage 1 | grep " bfs"; sha256sum /boot/home/config/non-packaged/add-ons/kernel/boot/bfs 2>/dev/null || echo "no bfs override (trunk bfs)"
rm -f bad-*.hpkg c*.hpkg l*.txt x.hpkg
aws s3 cp s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg x.hpkg --region us-east-2 --only-show-errors || exit 1
echo "probe copy: $(sha256sum < x.hpkg | cut -d' ' -f1) (pool $(grep '  amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg$' pool.sha256 | cut -d' ' -f1))"; rm -f x.hpkg
echo "== checkfs before"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set|errors|^.*nodes" | tr -d '\t'
echo "== #1254 A/B: aws s3 cp (CRT) x 100 under dirty-page pressure, fix BFS"; N=25 sh cploop-pressure.sh 2>&1 | grep -E "copies damaged|zero runs|aws:|rror"
sync
echo "== checkfs after"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set|errors|^.*nodes" | tr -d '\t'
echo ACC2-DONE
