# The review-slice screen bar, derived (2026-11-06)

Knuth (model quality), for russ's question of 2026-11-06 on Church's slice
screen bar ("a slice passes while missing up to ~8% of seeded violations"):
"I want our statistician ... to figure out the right answer and not just ask
us to make something up." The bar under study is the one in Church's design
note, `docs/plan/notes/review-without-sampling-2026-11-05.md` on branch
`rules-sampling` (684a1709), part 3: three seeded violations per rule, at
most about 8% of trials missed, no rule missed on all three; slices start at
13 rules (39 trials, at most 3 misses).

## What the slice is for, and what can fail

A slice exists so that every rule it holds is followed in every change. A
violation escapes when the change merges with it. Two backstops stand behind
a slice: each round re-reviews the whole change (Main's decision of
2026-11-05, in the design note), and a mechanized rule leaves the slices
altogether. So the quantity to bound is **escapes per change**, and the
bar is right when it holds that number to a target.

Three measured facts shape it, from `docs/plan/notes/nit-rounds-2026-11-05.md`:

- A single pass finds between a third and four fifths of what the passes
  together find (round-1 recall 0.13 to 1.0 per step).
- About 40% of the late findings are made by the fixes between rounds.
- Two passes of one model see different things, so passes sample.

## Derivation

**The stopping rule.** A change merges at the first round in which every
applicable slice reports no finding. Whatever is still in the change at that
round faces one pass, so a violation escapes with probability 1 - p there,
not (1 - p)^rounds. Earlier rounds only help with violations that were
present while something else kept the rounds going. Fixes add violations
late, and those meet the fewest passes.

**Systematic misses.** If a model never sees some fraction of violations (a
form of a rule it does not recognise), every pass of that model misses
them, and no number of rounds helps. The screen's three forms per rule probe
this only weakly: a form missed always is still one of three trials.

**What a pass of the screen proves.** With one-sided 95% Clopper-Pearson
bounds (exact binomial):

| Screen | Worst passing score | Recall it proves, 95% |
|---|---|---|
| 13 rules x 3 | 36 of 39 | slice >= 0.81 |
| 8 rules x 3 | 22 of 24 | slice >= 0.76 |
| 4 rules x 3 | 11 of 12 | slice >= 0.66 |
| one rule | 3 of 3 | that rule >= 0.37 |

So passing the screen proves about 0.8 for the slice and almost nothing per
rule. Its operating characteristic (probability of passing at true recall p,
exact, with the floor): at 13 rules, 0.87 at p = 0.95, 0.62 at 0.92, 0.44 at
0.90, 0.14 at 0.85, 0.03 at 0.80. It is a fair test of "about 0.9 or
better", not of 0.95.

**Escapes per change.** A simulation of the rounds (100,000 changes per
row; v violations at round 1; each found violation's fix adds a new one with
probability beta; "blind" is the fraction of violations a model never sees;
the code is in the appendix):

| Recall p | v | beta | blind | One model per round | Two families per round |
|---|---|---|---|---|---|
| 0.79 | 3 | 0.4 | 0 | 0.30 | |
| 0.79 | 8 | 0.4 | 0.05 | 0.93 | 0.11 |
| 0.90 | 3 | 0.4 | 0 | 0.12 | |
| 0.90 | 8 | 0.4 | 0.05 | 0.76 | 0.06 |
| 0.95 | 3 | 0.4 | 0 | 0.06 | |
| 0.95 | 8 | 0.4 | 0.05 | 0.70 | 0.04 |
| 0.99 | 8 | 0.4 | 0.05 | 0.66 | |

"Two families per round" means two models of different families each review
the slice in every round, and the change merges only when both are clean.
Alternating one model per round does not help (0.44 at p = 0.79, v = 8): the
final round is still one model. beta = 0.4 reads the 40% fix-introduced
share as a per-fix rate, which it is not; it is a parameter until the ledger
records fixes per round. The blind fraction is not measured at all; 0.05 is
an assumption, and the table shows why it matters more than p.

## Alternatives and their costs

A seed costs its generation (free for a mutant of Hoare's tool, about one
Argon run per 18 model-written seeds), one hand check of its key, and one
slice-review run per model screened. The hand check is the binding cost:
gen1's 13 usable seeds took about ten checks of the code.

1. **Church's bar as written** (39 trials per slice, at most 3 misses, no
   rule 0 of 3). Cost 39 seeds per slice. Proves slice recall >= 0.81;
   at that recall, about 0.3 escapes per change with fixes, much more with
   any blind spot.
2. **A larger single-model screen.** To prove 0.95 with misses allowed takes
   153 trials (at most 3 misses), and a model with true recall 0.97 passes
   it only 32% of the time, 0.98 63%, 0.99 93%. To prove 0.90: 76 trials, 3
   misses (passes at 0.97: 81%). Cost 2 to 4 times the seeds of (1), and it
   still says nothing about blind spots.
3. **Two families per slice per round**, each passing (1). No more seeds than
   (1) per model screened; twice the slice-review runs per round, on free
   routes. At the recall (1) proves, about 0.11 escapes per change with a
   5% blind spot per model, against 0.93 for one model.
4. **Mechanize the rule.** No escapes for that rule; a cost per rule in
   tooling, already Church's part 1.

## Recommendation

- Keep Church's per-slice screen (1); it fairly separates models near 0.9
  from models near 0.8 at a cost that hand-checked keys can bear.
- Run every slice with **two models of different families in each round**,
  both screened, and merge only when both are clean (3). It is the cheapest
  way to cut escapes, and the only one of these that reaches blind spots.
- State the target: these figures put it near **0.05 to 0.1 escapes per
  change** on slice rules with (3), against **0.3 or more** with (1) alone.
  russ's "every rule followed every time" is not reachable by any sampled
  reviewer; it is reachable only by (4).
- Measure what the bar assumes: the blind fraction (from the harvested
  natural escapes Church already plans, per model), and beta (fixes per
  round, a ledger column). Recompute this table when either is measured;
  the bar changes only if the measured escapes per change miss the target.

## Limits

The rounds model treats violations as independent and recall as one number
per slice; real recall varies by rule and form. Seeded violations are easier
than natural ones, so every recall here is an upper bound on natural recall
until the natural-escape calibration exists.

## Appendix: the computation

Python 3, standard library; run as `python3 -I calc.py`.

```python
import math, random

def binom_cdf(k, n, p):
    return sum(math.comb(n, i) * p**i * (1 - p)**(n - i) for i in range(k + 1))

def cp_lower(x, n, a=0.05):  # one-sided Clopper-Pearson lower bound
    if x == 0:
        return 0.0
    lo, hi = 0.0, 1.0
    for _ in range(100):
        m = (lo + hi) / 2
        if 1 - binom_cdf(x - 1, n, m) < a:
            lo = m
        else:
            hi = m
    return (lo + hi) / 2

def pass_prob(p, rules, per, maxmiss):  # exact, with the no-rule-all-missed floor
    q, dist = 1 - p, {0: 1.0}
    for _ in range(rules):
        nd = {}
        for m, pr in dist.items():
            for k in range(per):
                w = math.comb(per, k) * q**k * p**(per - k)
                if m + k <= maxmiss:
                    nd[m + k] = nd.get(m + k, 0) + pr * w
        dist = nd
    return sum(dist.values())

def rounds(p, v, beta, blind, families, trials=100000, seed=1):
    rnd = random.Random(seed)
    new = lambda: tuple(rnd.random() < blind for _ in range(families))
    escapes = 0
    for _ in range(trials):
        rem = [new() for _ in range(v)]
        while True:
            found, left = [], []
            for b in rem:
                hit = any(not bf and rnd.random() < p for bf in b)
                (found if hit else left).append(b)
            if not found:
                break
            rem = left + [new() for _ in found if rnd.random() < beta]
        escapes += len(rem)
    return escapes / trials
```
