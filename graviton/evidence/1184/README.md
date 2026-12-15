# Issue 1184 — haiku-launch walks the AZs on a capacity or Unsupported error

All runs: us-east-2, account 668984504585, canonical AMI ami-08bc39d16d7704259, this
branch's `graviton/scripts/haiku-launch`. Every box was terminated after collection.

1. **First-AZ path** (`20261215T192615Z_…_first-az.log`): `--type c9g.large` builds one
   candidate builder subnet per AZ that offers the type
   (`subnet-0f6d62f98eda8c2e8 subnet-01a0fd2b6d6a78cd9 subnet-0df64575553052055`) and
   launches i-06ab3c40b3ffc8d7c in the first one. This is the same box as the #1191 evidence.
2. **Real Unsupported, then the walk** (`20261215T193104Z_…_unsupported-walk.log`): t9g.medium is
   offered only in us-east-2a and us-east-2c. A logging shim on PATH puts us-east-2b
   first in the AZ-offering answer, so the first candidate is a subnet in an AZ that
   cannot host the type. Every call, including run-instances, goes to the real AWS CLI. EC2 answers
   `(Unsupported) … not supported in your requested Availability Zone (us-east-2b)`.
   The script logs it, moves to the next candidate, and launches i-0ac87b0411716e2e4 in
   subnet-01a0fd2b6d6a78cd9 (us-east-2c), rc 0. Two run-instances calls appear in the call log.
3. **Real non-capacity error fails fast** (`20261215T192615Z_…_spot_fail-fast.log`):
   `--spot` x8g.metal-48xl draws a real `MaxSpotInstanceCountExceeded`. The script
   reports "not a capacity error, not retrying" and exits 1 after one run-instances, with no box.

I did not draw a real `InsufficientInstanceCapacity`: no candidate type was short of
capacity during the session. The ICE branch is the same code path as Unsupported (one
case arm, counted separately), and `haiku-launch-selftest` covers it with an ICE-only and a
mixed ICE+Unsupported case.
