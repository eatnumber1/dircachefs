# qwen3.8-27b at medium fails the style screen (2026-11-16)

Knuth screened `yubaba/qwen3.8-27b#medium` (llama.cpp on Yubaba, Q4_K_M)
as a style reviewer: chain `s1d-qwen3.8-27b`, the style-1 corpus and its
F903 slices, run by `screen_driver.py --chain` from 2026-11-16 07:27Z to
2026-11-17 01:42Z. The early-failure rule (`slice_score.py --stop-now`)
stopped the chain after unit s24: even if every unscreened positive were a
hit, the lower bound of recall (exact one-sided 95% Clopper-Pearson, as
`slice_score.py` computes it) would stay under the bar. Unit s13 had one
unanswered run (opencode's compaction produced no summary), kept aside
unscored and run again.

The bar is the interim one, a recall lower bound of at least 0.81
(`review-without-sampling-2026-11-05.md`); F1013 replaces it with a bar
derived from review costs and outcomes. The counts below are kept so that
F1013 can rescore this run when that bar lands. The answers are
machine-local, outside git, under
`~/.cache/dcfs/foreman-13/runs/s1d-qwen3.8-27b/` on russ's machine.

Every capture was scored by `tools/agents/slice_score.py` at screen-tools
013737b43 (each capture's `commit:` line), the scorer the chains ran with,
in lane-15, where that branch is checked out; the note was written in
lane-30. The unit names below (s13, s24, k03) are from the chains' run
logs, which are machine-local too
(`~/.cache/dcfs/foreman-13/runs/TAG/run.log`).

The style counts (`captures/slices.txt`, one row, the style slice): 20
hits of 24 positives, recall lower bound 0.6582, 0 alarms and 0 cleans, 28
unanswered, 0 refused. The stop (`captures/stop.txt`, `--stop-now`,
exit 3) gives at best 35 of 39, a lower bound of 0.7805, under 0.81.

So 20 of the 24 keyed violations it answered were hits. No clean unit was
answered (0 cleans): the 28 unanswered are the 15 open positives and 13
clean units, so its alarm rate is unmeasured. Were all 15 open positives
hits, 35 of 39 would have a lower bound of 0.7805, under 0.81 (36 of 39
is the least that reaches it).

Its corpus-3 correctness screen, chain `c3d-qwen3.8-27b`, had already
stopped by the same rule after unit k03 (`captures/c3d-slices.txt`: 19
hits of 23 positives, recall lower bound 0.6451, 0 alarms on 2 cleans;
`captures/c3d-stop.txt`: at best 41 of 45, a lower bound of 0.8080, under
0.81). So at medium it passes neither reviewer screen.

No run at another effort follows. Knuth proposed it and Main agreed on
2026-11-16, in a session message: "Eighteen hours of yubaba's only slot
for a seat it doesn't hold costs more than what we would learn." The
[model-choice rule](../../rules/process/model-choice.md) allows an xhigh
screen run once medium fails, but each run holds Yubaba's one slot for
about 18 hours, for a reviewer seat the model does not hold. Its seats in
the mechanical, clerk and survey chains rest on other screens and do not
change.
