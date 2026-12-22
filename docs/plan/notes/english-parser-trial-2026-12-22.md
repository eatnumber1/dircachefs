# F199: an English parser for rules about rules, 2026-12-22

Written by: Claude Opus 5.5 (Dircachefs Mechanization). russ, 2026-12-22,
reopening F199: pull in an English parser "because English is code for AI, in
order to help mechanize rules about rules". Trial only: nothing here is built
in the repository.

**Result: do not adopt a parser as a check.** It found no real problem in our
rules, and it misses a contradiction as soon as the two rules use different
words. The check worth having about our rules needs no parser: 42 rule files
say `mechanized: none` though the inventory names a check that enforces them
(last section).

## What was run

- Text: `AGENTS.md` and `docs/rules/` at main 7e44d0707, without the imported
  Google and licence files and the generated indexes: 271 files, about 2,400
  sentences. Code spans were replaced by one word, and parentheses naming russ
  were dropped as provenance.
- Parser: spaCy 3.8.21 with two models of version 3.8.0: `en_core_web_sm`
  (13 MB, CPU) and `en_core_web_trf` (457 MB, a transformer, run on PyTorch
  2.8.0). Their model cards, for version 3.7, report labelled attachment
  scores of 0.899 and 0.939 on the makers' own test data
  ([sm](https://huggingface.co/spacy/en_core_web_sm),
  [trf](https://huggingface.co/spacy/en_core_web_trf)) and the MIT licence.
- An obligation is a verb with "must", "shall", "should" or "may", an
  imperative, or a verb with "never". The scripts were scratch and are not
  kept.

## What it found

| Measure | small | transformer |
|---|---|---|
| Time over the corpus | 10 to 17 s | 515 s |
| Same output when run again | yes, 3 runs, also on 1 thread | not shown: the second run had not finished |
| Obligations found | 270 | 332 |
| Rules with no actor ("X is never dropped") | 14 | 14 |
| Pairs giving opposite orders on one verb and object | 1 | 1 |
| Seeded contradictions found, same words | 3 of 5 | 5 of 5 |
| Seeded contradictions found, synonyms | 0 of 5 | 0 of 5 |
| Seeded contradictions found, implied | 0 of 5 | 0 of 5 |

- **The models disagree.** They share 204 obligations; the two lists together
  hold 398. About 8 of 40 sampled from the transformer's list are not
  obligations at all (a statement of fact, a quotation). That is one reader's
  judgement.
- **No actor: no real finding.** Of the 14 found by the transformer, all are
  invariants ("a Status is never dropped") or have the author as the plain
  actor.
- **Opposite orders: no real finding.** The one pair is
  `no-host-installs.md`, a rule and its stated exception.
- **Seeded contradictions** were 15 pairs written for this trial. "Never lower
  the coverage baseline" against "Reduce the coverage floor" is missed. So is a
  real case found by hand the same day: `load-agnostic-tests.md` still holds
  CPU budgets that `test/qemu/README.md` says are never a verdict (F834).

## The alternatives F199 names

- **A synonym list or word vectors** could reach the synonym class, not the
  implied one, and would raise the false alarms. Not tried.
- **Parsers in C++** (new tools are C++): Parsito is C++ under MPL 2.0, with
  English models under a non-commercial licence
  ([UFAL](https://ufal.mff.cuni.cz/parsito)). The limit found here is in
  comparing words, not in parsing, so another parser would not change it.
- **Semantic parsing (AMR) and constrained model extraction**: not tried. A
  model reading rules for conflicts is the one approach here that could reach
  the implied class. Its answer is a judgement, so it suits an occasional
  review whose findings a person or session checks, not the gate.

## What to check instead

Each rule file has a `mechanized:` field, which is already structured. The
inventory (`rule-mechanization/inventory.tsv`, 2026-12-10) classes a rule as
`checked` and names the check. On main, 42 of those files still say
`mechanized: none`: 7 of ours and 35 imported Google ones. A reader is told to
apply by hand what the build already enforces. The proposed work: confirm
each of the 42 against today's checks, correct the field, and make
`repo_shape` refuse a `mechanized:` value whose target or check does not
exist. russ decides, since it edits rule files.
