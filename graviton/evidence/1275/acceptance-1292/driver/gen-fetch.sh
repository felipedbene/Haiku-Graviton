#!/bin/bash
# gen-fetch.sh: write fetch.sh with fresh presigned URLs for every file under the bfsC-1275b/pkg/ prefix.
export AWS_REGION=us-east-2 AWS_DEFAULT_REGION=us-east-2
B=haiku-graviton-668984504585-us-east-2; P=bfsC-1275b/pkg
{ echo 'set -e; mkdir -p pkg'
for f in $(aws s3 ls s3://$B/$P/ | awk '{print $4}'); do
	echo "curl -sS -f -o pkg/$f '$(aws s3 presign s3://$B/$P/$f --expires-in 21600)'"
done; } > fetch.sh
