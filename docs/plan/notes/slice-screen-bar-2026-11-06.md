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
row; v violations at round 1, 3 for a small change and 8 for a large one,
both assumed, since no ledger counts a change's slice violations; each
found violation's fix adds a new one with probability beta; "blind" is the
fraction of violations a model never sees; the code is in the appendix):

| Recall p | v | beta | blind | One model per round | Two families per round |
|---|---|---|---|---|---|
| 0.79 | 3 | 0.4 | 0 | 0.30 | 0.05 |
| 0.79 | 8 | 0.4 | 0.05 | 0.93 | 0.11 |
| 0.90 | 3 | 0.4 | 0 | 0.12 | 0.01 |
| 0.90 | 8 | 0.4 | 0.05 | 0.76 | 0.06 |
| 0.95 | 3 | 0.4 | 0 | 0.05 | 0.00 |
| 0.95 | 8 | 0.4 | 0.05 | 0.70 | 0.04 |
| 0.99 | 8 | 0.4 | 0.05 | 0.66 | 0.03 |

"Two families per round" means two models of different families each review
the slice in every round, and the change merges only when both are clean.
Alternating one model per round does not help (0.44 at p = 0.79, v = 8): the
final round is still one model. beta = 0.4 reads the 40% fix-introduced
share as a per-fix rate, which it is not; it is a parameter until the ledger
records fixes per round. The blind fraction is not measured at all; 0.05 is
an assumption, and the table shows why it matters more than p.

## Alternatives and their costs

A seed costs its generation, one hand check of its key, and one
slice-review run per model screened. Generation is cheap: a mutant of Hoare's
tool costs nothing, and the protocol-corpus seed run of 2026-11-06 (one
Argon run on agy) wrote 18 seeded defects and decoys. The hand check is the
binding cost: on 2026-11-06 Knuth's check of those 18 against main 576ef13a
kept 13, after reading the code once per seed or so.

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

## The clean twin's false-alarm bar

Church's design screens each slice on one clean twin, answered per rule, and
sets no bar on its false alarms (Church, 2026-11-06: "that is part of what to
derive"). Let f be the chance that one rule's answer on a clean change is a
false finding, and N the rule answers in one round: rules per slice, times
the slices that apply, times the families per round (13 x 3 x 2 = 78, say).

**What a false alarm costs.** A change merges only on a round with no
finding, so a change with no violation still merges on its first round only
with probability (1 - f)^N, and each false finding costs an adjudication or
a fix (and a fix may add a violation, beta above):

| N | f = 0.005 | f = 0.01 | f = 0.02 |
|---|---|---|---|
| 26 | 0.88 clean, 0.13 false per round | 0.77, 0.26 | 0.59, 0.52 |
| 78 | 0.68, 0.39 | 0.46, 0.78 | 0.21, 1.56 |
| 156 | 0.46, 0.78 | 0.21, 1.56 | 0.04, 3.12 |

So the bar on f is set by N, not by the slice: holding false findings to
about half a finding per round needs f <= 0.5 / N, that is 0.019 at N = 26,
0.0064 at 78 and 0.0032 at 156.

**What a screen can prove.** No false alarm in n clean answers proves
f <= 1 - 0.05^(1/n), about 3 / n: 0.21 for one twin of 13 rules, 0.074 for
39 answers, 0.023 for 130, 0.0064 for 470. Proving the bar at N = 78 takes
about 470 clean answers, 36 twins of 13 rules, per model: one twin per slice
proves only that a model does not flag everything.

**What C2 showed.** A clean twin must be clean. On C2 (2026-11-06), Opus
flagged six of the eight units the corpus took as clean, merged changes;
all six flags were real, checked at each unit's tip. A flag on a twin
counts as a false alarm only after a hand check, and a twin built from a
merged change needs that check before it is used.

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
- Bar the clean twin loosely in the screen (no rule of the slice flagged on
  its twin; it catches a model that over-flags), and measure f where it is
  cheap: every declined finding in the ledger is a false alarm, one per rule
  answer of a real round. Hold the measured f to 0.5 / N for the N the
  slicing gives, and drop or retune a model or a rule's wording that misses
  it.

## Limits

The rounds model treats violations as independent and recall as one number
per slice; real recall varies by rule and form. Seeded violations are easier
than natural ones, so every recall here is an upper bound on natural recall
until the natural-escape calibration exists.

## Appendix: the computation

Python 3, standard library. Saved as `calc.py`, `python3 -I calc.py` prints
every figure of this note in about a minute and a half (91 s wall, Python
3.12, on 8 cores at load 9, 2026-11-06).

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

def min_n(bound, maxmiss):  # fewest trials whose worst pass proves `bound`
    n = maxmiss + 1
    while cp_lower(n - maxmiss, n) < bound:
        n += 1
    return n

def rounds(p, v, beta, blind, families, alternate=False, trials=100000, seed=1):
    # families: models that review each round; alternate: one per round, in turn.
    rnd = random.Random(seed)
    new = lambda: tuple(rnd.random() < blind for _ in range(families))
    escapes = 0
    for _ in range(trials):
        rem, r = [new() for _ in range(v)], 0
        while True:
            seen = [r % families] if alternate else range(families)
            found, left = [], []
            for b in rem:
                hit = any(not b[f] and rnd.random() < p for f in seen)
                (found if hit else left).append(b)
            if not found:
                break
            rem = left + [new() for _ in found if rnd.random() < beta]
            r += 1
        escapes += len(rem)
    return escapes / trials

if __name__ == "__main__":
    for x, n in [(36, 39), (22, 24), (11, 12), (3, 3)]:
        print(f"bound {x}/{n}: {cp_lower(x, n):.3f}")
    for p in (0.95, 0.92, 0.90, 0.85, 0.80):
        print(f"pass 13x3<=3 at p={p}: {pass_prob(p, 13, 3, 3):.2f}")
    for bound, miss in [(0.95, 3), (0.90, 3)]:
        n = min_n(bound, miss)
        cells = ", ".join(f"{q}: {binom_cdf(miss, n, 1 - q):.2f}"
                          for q in (0.97, 0.98, 0.99))
        print(f"prove {bound} with <={miss} misses: n={n}; pass at {cells}")
    for p, v, blind in [(0.79, 3, 0), (0.79, 8, 0.05), (0.90, 3, 0),
                        (0.90, 8, 0.05), (0.95, 3, 0), (0.95, 8, 0.05),
                        (0.99, 8, 0.05)]:
        one = rounds(p, v, 0.4, blind, 1)
        two = rounds(p, v, 0.4, blind, 2)
        print(f"escapes p={p} v={v} blind={blind}: one {one:.2f}, two {two:.2f}")
    print(f"alternating two, p=0.79 v=8 blind=0.05: "
          f"{rounds(0.79, 8, 0.4, 0.05, 2, alternate=True):.2f}")
    for n in (13, 39, 130, 470):
        print(f"no false alarm in {n} answers: f <= {1 - 0.05 ** (1 / n):.4f}")
    for big_n in (26, 78, 156):
        for f in (0.005, 0.01, 0.02):
            print(f"N={big_n} f={f}: clean round {(1 - f) ** big_n:.2f}, "
                  f"false per round {f * big_n:.2f}")
        print(f"N={big_n}: f <= {0.5 / big_n:.4f}")
```
