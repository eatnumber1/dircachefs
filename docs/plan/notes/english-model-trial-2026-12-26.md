# A small language model as a check of our English, 2026-12-26

Written by: Claude Opus 5.6. The question was whether a very small model that
runs on a CPU and is checked in could find sentences in our documents that
contradict or restate a rule. Trial only: nothing of it is built in the
repository, and the scripts were scratch.

**Result: do not check in a model.** russ, 2026-12-26, on that
recommendation: "Yes. Drop it". The models found two real contradictions among
59 flagged pairs, and a comparison of shared words found one of the two with no
model. [The parser trial](/docs/plan/notes/english-parser-trial-2026-12-22.md)
of four days earlier ended the same way.

## What was run

- Text: the 694 rule sentences of `docs/rules/` against 4,042 sentences of
  `README.md`, `docs/*.md` and `docs/explainers/`, at main b94573c. Sentences
  that copy a rule word for word were left out.
- Narrowing: for each sentence, the three nearest rules by an embedding model
  and the three that share the most rare words. That left 15,745 pairs of
  2.8 million.
- Models, all with the Apache-2.0 licence on their model cards, in their 8-bit
  form:
  - `cross-encoder/nli-MiniLM2-L6-H768` at b95119ce, 83 MB, and
    `cross-encoder/nli-deberta-v3-xsmall` at a1508764, 87 MB. Each says whether
    one sentence contradicts, follows from or is neutral to another.
  - `sentence-transformers/all-MiniLM-L6-v2` at 1110a243, 23 MB, for the
    narrowing.
- The comparison without a model: the weight of the rare words that both
  sentences have and, for a contradiction, a negation in only one of them.
- One reader, the author, judged the flagged pairs and set the models' limits
  after seeing the scores. That favours the models.

## Contradictions in our documents

| Method | Pairs flagged | Real problems |
|---|---|---|
| Both models above 0.7, and a similarity of topic above 0.6 | 59 | 2, in 3 pairs |
| Shared words at 0.5 or more, one side negated | 24 | 1 |

Without the limit on the topic the two models flag 403 pairs. Those were not
all read. The two real problems, in the documents at b94573c:

- `docs/manual.md` says "An `fsync` through dcfs is no sync point". The rule on
  [sync-point terms](/docs/rules/style/sync-point-terms.md) says that `FSYNC`
  is one. The manual means the periodic sync point. Both methods put this pair
  first.
- `docs/running-tests.md` says "There is no host-side test execution". The rule
  that [tests run in a guest](/docs/rules/style/tests-in-qemu.md) allows host
  tests, and the Python tests are host tests. Only the models found it.

## Restatements

The two models agree on 88 restatements (above 0.8), and shared words give 83
(at 0.5 or more). Seven are in both lists. By a rough count of the first 75 or
so, about two thirds of each list are true. Most of those describe how a rule is
carried out, which is the purpose of the document they stand in, so they are
not faults.

## Planted sentences

For 40 rules the author wrote a restatement, a contradiction and a harmless
sentence on the same subject, before running a model. They are in
[a table beside this note](/docs/plan/notes/english-model-trial-2026-12-26-planted.tsv).

| Method | Contradictions found | Harmless sentences flagged |
|---|---|---|
| Both models, limits as above | 8 of 40 | 0 of 40 |
| Both models, no limit on the topic | 14 of 40 | 0 of 40 |
| Shared words at 0.35 or more, one side negated | 8 of 40 | 4 of 40 |

The narrowing alone loses 7 of the 40 contradictions. Given the right pair,
the deberta model alone calls 35 of 40 contradictions by their name, but also
9 of the 40 harmless sentences.

## What a checked-in model would cost

- **Size**: 193 MB for the three files. The git pack of the repository was
  16 MB on 2026-12-26.
- **An inference engine** in the Bazel build. The trial used onnxruntime from
  Python.
- **Repeatability**: these files scale their integers at run time, so a score
  depends on the pairs in the same batch. One pair alone and in a batch of 32
  differed by up to 0.41 (on a scale of 0 to 1). The number of threads changed
  nothing. The files for different CPU types gave different scores. A check
  would need one pair at a time and fixed scaling. The trial did not compare
  two CPUs.
- **Time**: 157 s on two threads for the MiniLM2 model and 131 s on four for
  the deberta model, for all pairs (cloud container with 4 CPUs, 2026-12-26).

## What would change the answer

A model of this size that finds clearly more than shared words do, at a rate of
false alarms that a reader accepts. The planted sentences are the test to
repeat: a new candidate has to beat 8 of 40.
