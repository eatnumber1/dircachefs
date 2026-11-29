# F1234: the quota read runs only the meters a pool names

russ cancelled the MiniMax plan (russ, 2026-11-24: "I have canceled
Minimax."), and Main removed its pools from the local pools.toml. But
`dashboard_lanes.py quota` and `quota_reading.py` still ran every meter,
`minimax_meter.py` included, and kept the two MiniMax rows of
`quota.json` (row F1234). Main let the change go ahead on 2026-11-29 as
the Concierge scoped it: the meter and dashboard side only, nothing in
`admission.py`. The Concierge chose to remove the seed's two MiniMax
pools here (both Main's and the Concierge's, 2026-11-29, row F1234, not
russ's words).

## Slice 1: a meter no pool names is not run

`dashboard_lanes.configured_meters` reads the pools as the merged config
has them: the overlay (`$DCFS_POOLS`, else `~/.config/dcfs/pools.toml`)
replaces the seed's `pool` list whole, as `model_chain.merge_config` does
with a list. It returns the set of their `meter` names. The quota read
runs only those meters and drops a kept row of a meter no pool names. A
pools file that cannot be read runs every meter, as before, and says so
on stderr: a reading is never stopped by a broken config.
`quota_reading.py` runs and prints the same set.

`dashboard_lanes` reads the TOML itself with `tomllib` rather than
importing `model_chain`: that import pulls `admission` and its imports
into `land.py`'s own files, and `land_test` failed with "admission is no
file beside land.py".

The tests, at a8af6d384, fail on the code before it
(`captures/red_a8af6d384.log`, 2 of 2 targets fail):
`test_a_meter_no_pool_names_is_not_run`,
`test_a_kept_row_of_a_meter_no_pool_names_is_dropped`,
`test_unreadable_pools_run_every_meter` (both subtests) and
`test_a_meter_no_pool_names_is_neither_run_nor_printed`. At 9d9e21260
they pass, with `land_test` (`captures/green_9d9e21260.log`, 3 of 3).

## Slice 2: the MiniMax meter goes

With the seed's MiniMax pools gone, no pool names `minimax`, so nothing
reads `minimax_meter.py`. Slice 2 deletes the meter, its quota rows and
parser, the seed's pools, `dashboard.USAGE_METERS`'s `minimax`, and
`screen_driver.py`'s MiniMax week guard (`--max-week-pct`) and release
reader (`minimax_release`, `chain_release`). A minimax-coding-plan
screen now stops on its chain's mark alone, like any entry with no
meter.

The tests, at d353c173b, fail on the code before it
(`captures/red_d353c173b.log`, 2 of 2 targets fail):
`test_a_minimax_pool_is_an_unknown_meter` and
`test_a_minimax_entry_reads_no_meter`. At 8fd18e878 they pass, with the
other quota tests and `land_test` (`captures/green_8fd18e878.log`, 5 of
5).

## The rebase

The captures above ran before the branch was rebased from 5ccbde1bc onto
af6346f27, which changes none of the files this branch changes. The
commits they name are kept at
`refs/keep/f1234-minimax-meter/pre-rebase-bda1d55c8`. They are now
4541fc2a7 (a8af6d384), db60e4a73 (9d9e21260), bf8719d37 (d353c173b) and
28a366a55 (8fd18e878). At the rebased tip, every test the branch changes
passes, with `land_test` (`captures/green_rebased.log`).

Left as they are: `admission.py` and `formal/admission_*` (admission is
paused, row F1243), `deferred_launch.py`'s MiniMax example and its test
fixtures (self-contained pool data), `repo_shape.py`'s model families
and `config/model_identity.tsv` (facts about models, not the plan).
