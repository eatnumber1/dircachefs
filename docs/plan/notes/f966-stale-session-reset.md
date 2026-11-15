# F966: a meter's reading across its window's reset

Row `docs/plan/followups/F966.tsv`; the model is
`formal/README-admission-reservation-ledger.md`, and the production
behaviour is in `tools/agents/README.md` (admission). This note lists the
captures in `f966-stale-session-reset/captures/`, each made by a capture
helper (the command, working directory, exit status and date are in its
header), with the commit that added it.

`fold-carbon-red.log` and `fold-carbon-green.log` are the only two taken
without `--nocache_test_results`. Their bodies show the tests ran: both
stream the unittest output ("Ran 83 tests", and in the green "Ran 111
tests" and "OK"; the red ends "FAILED (failures=4, errors=3)"), which a
result served from Bazel's cache does not print, and no target line says
"(cached)".

| Capture | What it shows | Commit |
|---|---|---|
| `stale-reset-red.log`, `stale-reset-green.log` | a reading of an ended window is not current: the tests fail, then pass | 3ed4ec35b, 3ac43b50c |
| `falsy-reset-red.log`, `falsy-reset-green.log` | an empty or missing reset is no reading | 39587016b, bd7691ca7 |
| `reset-boundary-model.log`, `reset-boundary-counterexample.log` | the model admits a fit job across a reset; the production before F966, as a known bug, fails it | ae64ade97 |
| `reset-boundary-red.log`, `reset-boundary-green.log` | a meter reset less than a window ago is a new window | 80e0cc1c8, c46cecc01 |
| `retired-window-red.log`, `retired-window-green.log` | a window its meter stopped reporting is gone, not stale | 0a6199dc1, b19552488 |
| `fold-carbon-red.log`, `fold-carbon-green.log` | a new window is read now, under the ledger's lock (Carbon's review) | c5f9c9e19, caf42a2b9 |
| `stale-meter-model.log`, `stale-meter-counterexample.log` | a meter unread for a whole window refuses; the pre-review model (Hamming, F966 B2) fails it | d4ebf4da2 |
