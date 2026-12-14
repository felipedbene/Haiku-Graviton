# redacted: AWS account ID -> <ACCOUNT_ID>, presigned URL query -> <PRESIGNED>
# Repack the installed haiku.hpkg with the #1167 kernel_arm64 (ARM=after|before), method of #1008/#898.
set -e
ARM=after
pkgman install -y curl 2>&1 | tail -n 1; command -v curl
cd /boot/home && rm -rf rp && mkdir rp && cd rp
curl -sS -f -o kernel_arm64.fix 'https://haiku-graviton-<ACCOUNT_ID>-us-east-2.s3.us-east-2.amazonaws.com/s1167/kernel_arm64.after?<PRESIGNED>'
echo "cd201c3a5361b3cf1c10b78e780cc7d32439184bfcd4d227b3837df29f654712  kernel_arm64.fix" > sums; sha256sum -c sums
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"; sha256sum "$P"
mkdir x && package extract -C x "$P"
sha256sum x/kernel_arm64
cat kernel_arm64.fix > x/kernel_arm64
sha256sum x/kernel_arm64
package create -C x ../haiku-new.hpkg && ls -l "$P" ../haiku-new.hpkg
mv ../haiku-new.hpkg "$P"; sync; sha256sum "$P"; cd /boot/home && rm -rf rp; sync
echo REPACK-OK
