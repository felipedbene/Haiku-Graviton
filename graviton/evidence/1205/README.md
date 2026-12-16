# #1205 step 5 evidence: the amazon_cloudwatch_agent hpkg, before review

Builder `i-0c1bde430d410275b` (builder AMI from `/haiku-graviton/builder-ami-id`,
hrev59996, `golang-1.26.1-3` from green), us-east-2, 2026-12-16. Build-side
only: the live acceptance on a canonical box (StatsD counter and a tailed log in
CloudWatch, start/stop/status, a reboot, `DeBeOS/Host` still flowing) comes
after the review.

The fork tag `v1.300075.0-haiku.2` does not exist yet (fork PR
felipedbene/amazon-cloudwatch-agent#1 is unmerged). For this run the builder's
checkout of the fork branch got a **local** tag of that name on
`53cfda745141afafa707fc4a330b74ef532debdf`, the commit `SOURCE` pins, and
`build-hpkg.sh` was given that checkout as `SRC`. Nothing was pushed.

| file | what |
|---|---|
| `20261216T0240Z_…_fork-tests-and-mutation.log` | fork unit tests natively on haiku/arm64 with the overlay modfile (`translator/cmdutil`, `translator/config`: ok); the same tests with the drop function made a no-op: 2 FAIL; a translator run on the default config (no `.tmp` input, so the translator fell back to the default config: `disk`, `mem` dropped, no metrics pipeline); `config-downloader` failing without `common-config.toml`, which led to commit 927d6eb |
| `20261216T0246Z_…_build-hpkg-checkpool-smoke.log` | `build-hpkg.sh` refusing a checkout with a stray file; the real recipe run (agent reports `CWAgent/1.300075.0-haiku.2 (go1.26.1; haiku; arm64)`, digest stamped, zlib hpkg); `package list` of the result; `haiku-hpkg-provenance check-pool` ok; the packaged `config-translator` on a mixed config (`cpu`, `mem`, `processes` dropped with `I!` lines; TOML keeps `inputs.logfile` and `inputs.statsd`; `-schematest` valid); packaged `config-downloader -download-source default` with the template |

The hpkg from this run is not staged anywhere: it was built from a local tag.
It is rebuilt from the real tag once the fork PR is merged and tagged.
