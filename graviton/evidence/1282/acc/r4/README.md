# #1282 / PR #1289, round 4: `orphan1282 iobusy 3000` with the fixed check

`d812208643` changes how `iobusy` is judged (delta review point 13, option (c)):
- The used-page growth is printed for information only, and the control phases are gone.
- The test FAILs if no round truncated a wired page.
- The real check for an orphan that is never freed is `VMCache::Delete()`. It panics ("still has orphaned wired pages") when the cache of a round's unlinked, unmapped file goes away.

The box was `i-05c87a4aa43a5bf81` (`1282-r4-metal`, c9g.metal-48xl, us-east-2), now terminated. It ran the B kernel (`487d70ae…`, #1289 + #1290) three times back to back, with no reboot in between:

| Run | Result | Waiter wired at truncate | Used-page growth (info) |
|---|---|---|---|
| `r4metal-B-iobusy3k-014103` | PASS, no panic | 3000 / 3000 | +3107 |
| `r4metal-B-iobusy3k-014148` | PASS, no panic | 3000 / 3000 | −2504 |
| `r4metal-B-iobusy3k-014234` | PASS, no panic | 2999 / 3000 | +1708 |

The growth swings from −2504 to +3107 between identical runs of the same kernel. That is why it can't be the gate on this box: at most one page per round could be leaked as an orphan.

Files: `table-r4metal.md`, `results/`, `drive-r4metal.log`, `drive5.sh`.
