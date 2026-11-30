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
into `land.py`'s own files. With the import and its Bazel dep,
`land_test` fails with "admission is no file beside land.py"
(`captures/red_model_chain_import.log`). That ran at 661694451, two
commits on top of 2e60f0c61 that are not to land, kept at
`refs/keep/f1234-minimax-meter/model-chain-import`. It finds the pools
file as `dashboard.load_pools` does (the review's finding of
2026-11-29): the home is `$HOME`, else the user's, and the default file
may be missing when the normalized paths match, as in
`model_chain.load_config`.

The tests, at a8af6d384, fail on the code before it
(`captures/red_a8af6d384.log`, 2 of 2 targets fail):
`test_a_meter_no_pool_names_is_not_run`,
`test_a_kept_row_of_a_meter_no_pool_names_is_dropped`,
`test_unreadable_pools_run_every_meter` (both subtests) and
`test_a_meter_no_pool_names_is_neither_run_nor_printed`. They pass at the
tip (below).

The review's fixes add tests at b270ae3af and d80af047c (the first set no
HOME, so its default-file test failed on its own KeyError; d80af047c
gives it one). At d80af047c only
`test_the_default_pools_file_named_another_way_may_be_missing` fails, on
the stderr line of a default file compared as a string
(`captures/red_d80af047c.log`). `test_pools_that_are_not_tables_run_every_meter`
and quota_reading's `test_unreadable_pools_run_and_print_every_meter`
pass there: they pin what the code already did, naming the errors it
reads as unreadable pools.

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
`test_a_minimax_entry_reads_no_meter`. They pass at the tip (below).

The deletion's commit also changes expected values of the other quota
tests: the row count, the Ollama row's index and two asserts re-aimed
from a MiniMax row to the Cloudflare one. They follow from the two
removed rows, and no capture shows them failing first: Main ruled that
none is needed and that they are recorded under the commit's corrected
Weakens: reason, in a plan commit beside it (Main's ruling, 2026-11-29,
row F1234, not russ's words).

## The commits

The hashes above, and those in the captures' headers, are the branch's
before it landed: it was rebased once by hand (from 5ccbde1bc onto
af6346f27) and once by `land.py` onto the main it found, so none of them
is in main's history. They are kept in lane 29's repository
(`~/Sources/dircachefs/lanes/lane-29`, not the main checkout's), under
`refs/keep/f1234-minimax-meter/`: `pre-rebase-bda1d55c8` holds a8af6d384
and d353c173b; `pre-land-f9543d809`, the tip Hamming found landable,
holds 4541fc2a7, bf8719d37, 2e60f0c61, b270ae3af, d80af047c and
f7f0f5acc; `model-chain-import` holds the scratch commit 661694451. Each
named commit is on main as:

| Named here | Before land | On main | What it is |
|---|---|---|---|
| a8af6d384 | 4541fc2a7 | 494739bd5 | slice 1's tests (red) |
| d353c173b | bf8719d37 | 42c955fb8 | slice 2's tests (red) |
| 2e60f0c61 | 2e60f0c61 | a4da58af5 | the README's kept rows |
| b270ae3af | b270ae3af | 0700e120d | the review's tests |
| d80af047c | d80af047c | 77b5df841 | their HOME fix (red) |
| f7f0f5acc | f7f0f5acc | df110be72 | `green_tip.log`'s commit |
| 661694451 | 661694451 | none | the scratch import (red) |

The landed tip is cab0fec93. At f7f0f5acc every test of `//tools/...`
passed with `--config=fast` (`captures/green_tip.log`); land's presubmit
ran again at the landed tip.

Left as they are: `admission.py` and `formal/admission_*` (admission is
paused, row F1243), `deferred_launch.py`'s MiniMax example and its test
fixtures (self-contained pool data), `repo_shape.py`'s model families
and `config/model_identity.tsv` (facts about models, not the plan).
