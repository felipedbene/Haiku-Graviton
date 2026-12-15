# Issue 1185 — a failed native bake keeps its log and reports the error

Run: 20261215T193806Z, us-east-2. This branch's `haiku-native-bake-driver bake` was run locally with the
`haiku-oven-native-bake` CodeBuild project's environment and `HG_SOURCE_COMMIT=f4ba29f007f0`, so the
on-box `haiku-native-image-bake` is this branch's too. `AMI_NAME_PREFIX=w1185-forced-fail` scopes the
stale sweep and the instance tags to this test. Builder: pinned builder AMI **ami-01c56b0e3cee85419**,
i-09a4eb27fd7cc06cc (c8g.xlarge), reaped by the driver.

**Forced failure.** `HG_SSM_RUN` points at a wrapper (`*_injection.log`) that passes every
ssm-run call through unchanged except the bootstrap. Into the bootstrap it inserts three things before the bake starts:
- a `command -v timeout` report;
- `pkgman install aws_cli`, because the pinned builder AMI has no `aws`, see below;
- an `aws` shim first on PATH that refuses only `aws s3 sync`.

So the bake fails for real in step `pool`, and the log upload (`aws s3 cp`) still goes through the real CLI under the builder's instance role.

Result (`*_driver.log`):
- the driver prints the **failure report**: timings, the S3 URL of the full log, the error lines
  (`fatal error: …`, `!!! … FAILED in step 'pool' rc=1`) and the failed step's section;
- `bake.log uploaded to s3://…/import/haiku-ec2-native-1797363486-local-3897049.bake.log.gz`.
  The object existed (460 bytes, `*_s3-object.json`) and decompresses to the full bake.log
  (`*_bake.log-from-s3.log`). It was **deleted** after collection;
- the driver reaps the builder (`terminated`), rc 1.

**`timeout` on the builder AMI:** `builder timeout(1): /boot/system/bin/timeout`. It is present. The upload is
still bounded by hand (`LOG_UPLOAD_SECS`) so that it does not depend on that.

**Found on the way (issue #1246):** the pinned builder AMI predates aws_cli (#1190). `aws` is MISSING
there, and every current trunk native bake fails at `tools`. The oven's own run at 19:02Z today failed
exactly so. The first attempt here (`*_attempt1-no-aws-on-builder.log`) hit the same gap in the
injected line, before the bake started.

I did not reproduce a MAKE-RETRY with rc 0 live: the openssh make flake is intermittent. That path (upload on
rc 0 when bake.log has MAKE-RETRY, and the serial `make -j1` retry on Haiku only) is covered by
`haiku-native-bake-driver-selftest`.
