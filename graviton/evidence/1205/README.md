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

## Round 2 (fixes for the review of #1259)

Builder `i-04fd7e25a51b688a8` (same AMI and golang), us-east-2, 2026-12-16,
terminated after the run. The fork is at
`393b212ef9ab7c76acb0b41c9d6699a568c624ff`, the commit `SOURCE` now pins. Again a
**local** `v1.300075.0-haiku.2` tag on the builder's checkout, nothing pushed.

| file | what |
|---|---|
| `20261216T0321Z_…_round2-fork-tests-mutations-build-hpkg.log` | fork tests natively on haiku/arm64 (`translator/cmdutil`, `translator/config`, `translator/context`, `tool/translator`: ok; the new `TestHaikuCheckSomethingToRun*` and `TestHaikuTarget` pass; `TestGenerateMergedJsonConfigMapHaiku` skips its linux half on haiku). Three mutations, each FAILs the matching test: the translator not calling the check, the check never refusing, `haikuTarget` ignoring `-os`. `build-hpkg.sh` builds the hpkg, and `check-pool` says ok. The first standalone `haiku/build.sh` run in this log hit a one-off `compile: exit status 255` and wrote no binaries, so its smoke steps failed (exit 127). The `build-hpkg.sh` build after it succeeded, and the next file reruns those steps on its binaries |
| `20261216T0349Z_…_round2-empty-config-and-ctl.log` | the hpkg ships `data/licenses/{MIT,Amazon Software License}` and declares both. The packaged `config-translator` on upstream's `-c default` config (mem and disk) exits 1 with `haiku: nothing is left to run` and writes no TOML. The empty config the old drop produced (same as an agent-only JSON: an empty `[agent]` TOML and no YAML) makes the real agent exit rc 1 within 1 s: `E! Error running agent: cannot resolve the configuration: … amazon-cloudwatch-agent.yaml: no such file or directory`. That is the crash loop the review predicted. The branch's ctl with the packaged binaries: `-a start` unconfigured refuses (rc 1, no `etc/enabled`, no `launch_roster` call); `-a fetch-config -c default -s` fails with the translator's lines and `Configuration validation first phase failed` (rc 1, no TOML, no `etc/enabled`); `-a stop` with nothing running still calls `launch_roster stop` |

This hpkg is not staged anywhere either.
