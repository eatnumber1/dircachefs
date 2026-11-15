# F966: a meter's reading across its window's reset

Row `docs/plan/followups/F966.tsv`; the model is
`formal/README-admission-reservation-ledger.md`, and the production
behaviour is in `tools/agents/README.md` (admission). This note lists the
captures in `f966-stale-session-reset/captures/`, each made by a capture
helper (the command, working directory, exit status and date are in its
header), with the commits that added it, named by subject after its
"F966: tools:", "F966: formal:" or "F966: admission:", which a rebase
keeps.

`fold-carbon-red.log` and `fold-carbon-green.log` are the only two taken
without `--nocache_test_results`. Their bodies show the tests ran: both
stream the unittest output ("Ran 83 tests", and in the green "Ran 111
tests" and "OK"; the red ends "FAILED (failures=4, errors=3)"), which a
result served from Bazel's cache does not print, and no target line says
"(cached)".

| Capture | What it shows | Commits |
|---|---|---|
| `stale-reset-red.log`, `stale-reset-green.log` | a reading of an ended window is not current: the tests fail, then pass | "tests: a reading of an ended window is not current", "a reading whose window has reset is not current" |
| `falsy-reset-red.log`, `falsy-reset-green.log` | an empty or missing reset is no reading | "tests: an empty or missing reset is unreadable", "a missing or empty reset is no reading" |
| `reset-boundary-model.log`, `reset-boundary-counterexample.log` | the model admits a fit job across a reset; the production before F966, as a known bug, fails it | "a fit job is admitted across a window's reset" |
| `reset-boundary-red.log`, `reset-boundary-green.log` | a meter reset less than a window ago is a new window | "tests: a reset meter is a new window, not no answer", "a meter reset less than a window ago is a new window" |
| `retired-window-red.log`, `retired-window-green.log` | a window its meter stopped reporting is gone, not stale | "tests: a window its meter stopped reporting is gone", "a window its meter stopped reporting is gone, not stale" |
| `fold-carbon-red.log`, `fold-carbon-green.log` | a new window is read now, under the ledger's lock (Carbon's review) | "tests: a new window is read now, under the lock", "a new window is read now, under the lock" |
| `stale-meter-model.log`, `stale-meter-counterexample.log` | a meter unread for a whole window refuses; the pre-review model (Hamming, F966 B2) fails it | "a meter unread for a whole window refuses" |
| `pick-view-red.log`, `pick-view-green.log` | the pick judges the windows check judges (Hamming's seat f966j) | "tests: the pick judges the windows check judges", "the pick judges the windows check judges" |
