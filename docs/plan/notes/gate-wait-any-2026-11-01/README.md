# The gate's wait on any release: the evidence (2026-11-01)

The measurements behind the change that makes the claim at the head of the
gate's line wait on every unit it found occupied, not on the first
(`tools/agents/README.md`, "bazel_gate", "What the order costs";
`formal/README.md`, "The gate model", "The wait on any release"). The files
are kept as they were written in the maintainer's scratch directory
(`~/.cache/dcfs/evidence/`), except the scripts' docstrings, which were
corrected here: they called the scripts scratch, the sampler's said 10 minutes
(the log's run was given 3600 s) and the simulation's called `P0` "the gate as
it is". The two scripts are stored as `.txt`, so that they are data, not
Python code the repository would build and test.

| File | What it is |
|---|---|
| `gate_sim.py.txt` | A simulation of the admission policies: 4 units, a light claim takes 1 and a full one 2, Poisson arrivals, lognormal durations (light mean 5 minutes, full mean 25, 70 % light), 400 jobs per run, 40 seeds per rate. `P0` is the gate before 2026-10-31 (no order: a waiter lets go of everything and blocks on the lowest occupied unit), `P1` the gate from 2026-10-31 (the head keeps admission and wakes only on the release of the unit it blocks on), `P1a` the head woken by any release, which this change gives. |
| `gate_sim.out` | Its output: per rate and policy the mean wait of a light and of a full claim, the longest of each, the makespan and the utilisation, in minutes. |
| `gate_sample.py.txt` | A sampler of the host's slots (`/tmp/opencode/dcfs-bazel-slots`) every 30 s: the load average, and the holders and waiters of each file, read from `/proc/locks` (a waiter's line starts with `->`) and told apart by inode. It starts no job. |
| `gate_sample-after-2026-11-01.log` | An hour of its samples (107) on 2026-11-01, with the gate from 2026-10-31 on the host. |

What the README quotes from them:

- At one claim per six minutes the mean wait of a light claim is 29.1
  minutes for `P0`, 232.7 for `P1` and 27.0 for `P1a`; the longest wait of a
  full claim 588.4, 464.6 and 110.6 (`gate_sim.out`, "arrival rate 1 job/6
  min").
- In the log a gate waits (`waiting_gates` above 0) in 56 of the 107 samples,
  and in 11 of those fewer than four units are held (`held` below 4): a unit
  stood free while a claim waited. Some of those may be a full head that holds
  one unit and waits for a second, which no wait can help; the log does not
  tell them apart.
