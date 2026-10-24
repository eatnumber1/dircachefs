# Do embedding models beat deterministic baselines on dcfs's data?

Plan step 25.27-exp, measured 2026-10-24 by Claude Sonnet 5.5 for russ. The
survey (`~/.cache/dcfs/foreman-runs/25.27-emb/report.md`, sections 3 and 4)
recommended measuring before building a hermetic runtime or putting weights in
the repository. This is that measurement: three uses, each against its
deterministic baseline, on the same inputs. Everything below is produced by
`bazel run //tools/embeddings:benchmark`; `README.md` here says how to rerun
it, and `results/` holds the files this note quotes.

## Verdicts

Under `docs/rules/style/no-statistics-on-the-knowable.md`, a tie goes to the
deterministic check. The margins are the survey's.

| Use | Margin to beat | Best model | Verdict |
|---|---|---|---|
| 0, duplicate code (**provisional**, see below) | precision@20 >= 50% on pairs the baseline misses | 3/20 = 15% (all three models) | **No.** Deterministic. |
| a, rule retrieval per hunk | recall@30 up 10 points or more | +7.3 points (bge-small hybrid, 75.1% against 67.8%) | **No.** Deterministic. |
| c, rule paraphrases | 2 or fewer false positives while beating n-grams | 18 false in the best 30 flagged (bge-small); no model beats n-grams | **No.** Deterministic. |

No model earns a hermetic runtime or weights in the repository on this data.
Use a is the closest (a hybrid gains 2 to 7 points and wins on one kind of
hunk, comments), and a deterministic trigger for that kind of hunk is the
cheaper next step (see Use a).

**The use 0 verdict is provisional.** Since this benchmark was briefed, the
plan settled that compiler-based engines are primary for duplicate code: AST
hashing (25.27a1), then LLVM IR similarity, with embeddings only an advisory
last pass. The use 0 baseline here (token winnowing and call-multiset Jaccard)
is weaker than those engines, so a model win against it would have overstated
the case; the model did not win even against it. The real question, what
embeddings find that the AST and IR engines miss, is re-measured once those
engines exist (follow-up F57). The use 0 code (`tools/embeddings/use0.py`,
`cpp_funcs.py`), the ground truth (`data/use0_families.tsv`) and the hand
labels (`data/use0_adjudication.tsv`) are kept so that re-run reuses them.
Uses a and c are unaffected.

**The landing left the runtime out.** Step 25.27 brought this note and the
deterministic half of the benchmark onto main, and not the model half:
`embedder.py`, `benchmark.py`, `use0.py`, `use_a.py` and `use_c.py`, the ten
model pins in `MODULE.bazel` and `tools/sbom/pins.json`, and the torch and
transformers part of the pip lock. The orchestrator ruled on 2026-10-24 (F65)
that nothing in the repository runs a model, and no model earns a place in
it on this data. So the `bazel run` commands under Reproducing are not on
main; the section below says how to restore them.

## Method

**Models**, pinned in `MODULE.bazel` as one `http_file` per file at a Hugging
Face commit, each with its sha256 (the table in `tools/embeddings/README.md`
lists every file). The weight files' sha256 equal the ones the survey recorded.

| Model | Revision | Weights sha256 (first 16) | Pooling |
|---|---|---|---|
| `ibm-granite/granite-embedding-30m-english` | `9b5b096411652ec1189c68fcfb90d0a82c5b45af` | `3b1fcdc9c5eb954f` | CLS |
| `microsoft/unixcoder-base` | `5604afdc964f6c53782a6813140ade5216b99006` | `6732b60037b086557` | mean, `<encoder-only>` prefix |
| `BAAI/bge-small-en-v1.5` (control) | `5c38ec7c405ec4b44b94cc5a9bb96e735b38267a` | `3c9f31665447c891` | CLS |

All three run on the CPU in float32 through PyTorch 2.14.1 (CPU build) and
transformers 5.20.2, from the hashed `tools/embeddings/requirements_lock.txt`.
Input is cut to 512 tokens including the special ones (granite and bge-small
cannot take more; UniXcoder could take 1024 but is held to 512 for equal
footing). Vectors are L2-normalised, scores are cosines. The tokenizers are
built from the pinned files with the `tokenizers` library (granite and bge:
their `tokenizer.json`; UniXcoder: byte-level BPE from `vocab.json` and
`merges.txt`). Float results can differ in the last bits between hosts; the
comparison is of rankings.

**Cross-check.** The two 301-query use a retrievals of granite and bge-small
were rerun once in a throwaway virtualenv with the Hugging Face
`AutoTokenizer` (an independent tokenizer path) before this note was written:
recall@10/@30 = 147/205 (granite) and 138/205 (bge-small) of 301, exactly the
numbers in the table below. The virtualenv and the downloads under
`~/.cache/dcfs/emb-exp` were deleted afterwards. Only the Bazel target's
numbers are reported here.

**Hand labels.** Where a use needs a judgement (is this pair a duplicate; does
this sentence restate that rule), the judge was the benchmark's author, an LLM,
reading the text of both sides. The labels are in `data/*_adjudication.tsv`
with a reason each, so russ can overrule any. A pair in a top list with no
label counts as wrong, never as right; no list here has one unlabelled.

**Tree.** The benchmark reads `dcfs/`, `bench/`, `docs/rules/`, `.claude/` and
`CLAUDE.md` of the checkout it runs in. These numbers are from the tree of
`71f9842a` (this branch's parent; the branch changes none of those paths).

## Data sizes and run times

| Use | Inputs | Texts embedded per model |
|---|---|---|
| 0 | 167 `.cc`/`.h` files; 2513 function definitions; 859 gtest `TEST` bodies and 287 functions under 10 tokens dropped; **1367 functions, 933,661 pairs**; 23 ground-truth pairs in 7 families | 1367 |
| a | 871 rows of `review-findings.tsv`; **301 usable** (a `file:line`, a rule cell that resolves, code recoverable from git: 248 at the step's last commit, 53 at the file's last commit before the row's date); 84 name a rule file, 217 name a docs/style.md section only; corpus **505 rule files** (273 outside the Google stubs) | 806 (505 rules + 301 queries) |
| c | **273 rules** (the Google stubs left out) in 792 units (titles, paragraphs, bullets); 36 checklist questions with a rule link = **66 known (question, rule) pairs**; 104 population units (`.claude/**/*.md`, `CLAUDE.md`) = 28,392 pairs | 932 |

Embedding wall-clock seconds per model (granite / UniXcoder / bge-small), from
`results/use*.json`: use 0 697 / 1160 / 1150, use a 351 / 1342 / 933, use c 282
/ 2060 / 1077. **These are not speeds.** The machine was shared (load average 30
to 48 on 8 cores) and the benchmark runs at nice 10 under `bazel run`, so when I
looked it had about 0.4 of one core; the whole run took roughly 2.5 hours. The
truncated share was 3 to 5% (use 0, 44 to 68 functions), 6 to 7% (use a, 52 to
59 texts) and 2% (use c) of the texts. Granite is the cheapest by 1.7 to 7
times.

## Use 0: duplicate code (provisional)

Function bodies (comments removed) of `dcfs/` and `bench/`, every pair ranked.
Baselines: normalized-token winnowing (identifiers, numbers and literals
replaced by their class; k = 5, window 4; Jaccard of the fingerprint sets) and
the Jaccard of the call multisets (functions with under 3 calls score 0).
Models: cosine of the function-body vectors. Equal scores are ordered by the
smaller function's token count, biggest first, as a clone report would. The
ground truth is the survey's families plus the duplicated-logic findings of
`gemini-sweep-2026-10-17.md` that still hold (`data/use0_families.tsv` says
which it left out and why): read-to-EOF (5 functions), `DescribeWaitStatus`
(2), `DecodeAttr`/`GetStub`, `MountId`/`MountIdFromStatx`,
`ReadDirNames`/`ListDirectory`, `RunProgram`/`RunCommand`/`DcfsProcess::Start`
and `ErrnoOf` (4), 23 pairs in all. "The baseline finds" a pair when it is in
the top 50 of either ranker; the table below also gives the baselines as
threshold detectors (winnowing >= 0.5, my choice; call-Jaccard >= 0.75, the
survey's figure).

| Method | Truth in top 20 / 50 / 100 | Its own top 20 are duplicates (truth + hand labels) |
|---|---|---|
| winnowing | 0 / 1 / 1 of 23 | **17/20** |
| call-multiset Jaccard | 0 / 1 / 1 | 9/20 |
| granite-embedding-30m | 3 / 4 / 4 | 4/20 |
| unixcoder-base | 3 / 3 / 3 | 4/20 |
| bge-small-en-v1.5 | 3 / 3 / 3 | 4/20 |

The detectors flag 3376 pairs (winnowing, 10 of the 23 truth pairs) and 148
(call-Jaccard, 1 truth pair, also flagged by winnowing). The truth is a weak
yardstick here: winnowing's top 20 are real copies the survey never listed
(`DirCacheFS::Mknod`, `Mkdir` and `Symlink` share a body; the four
`TraceRecorder::*End` hooks; `AppendDirEntries` and its `Plus`; `FillAttr`,
`FillXattrs`, `FillSymlink`; `setfsuid` and `setfsgid`; a `CountRows` helper
copied into two tests). Seventeen of its twenty are `dup` by my label, the
other three `pattern`.

**The measure.** Precision@20 on the pairs the baseline misses: walk a model's
ranking, skip what the baseline finds, take the first 20. All three models: 3
of 20 are duplicates (**15%**; the margin is 50%), and the 3 are the
`ErrnoOf` pairs of `backing.cc`, `backing_test.cc` and `dir_cache_fs_test.cc`,
which winnowing's detector flags too. Of the other 17, 14 to 16 are identical
one-line helpers (`Path`, `AppendBytes`, `Escape`, `Blob`, `TestDeviceId`, four
copies of a `static auto *hook` lambda) that both sides score 1.0 and the
baseline's top 50 leaves out only for being tiny, and 1 to 3 are extractor
artifacts (a lambda inside a function taken for a function). Against the
detectors instead of the top 50, a model's 20 contain 0 duplicates (granite)
or 2 (UniXcoder, bge-small).

**Pairs only one side finds.** Of the 23 truth pairs, the detectors flag 10;
a model ranks 3 or 4 of them in its top 100 and every one of those is also
flagged by winnowing. Embeddings alone found none. The detectors alone found
6 or 7 more: the six read-to-EOF pairs among `ReadProcFile`, `ReadReport` and
the two `ReadAll` of `subprocess.cc` and `testonly/files.h` (`ReadProcFile` ~
`ReadReport` ranks 1144 under winnowing, 253 under call-Jaccard and 848 to
1059 under the models), and, for UniXcoder and bge-small, `DescribeWaitStatus`
(winnowing 115, granite 48, UniXcoder 191, bge 340). Neither side finds the
survey's Type-3/4 family, which was the hope for embeddings:
`RunProgram` ~ `RunCommand` ranks 3450 (UniXcoder, best), 4760 (call-Jaccard),
16541 (granite), 21698 (bge), 32577 (winnowing) of 933,661, and
`DcfsProcess::Start` ranks 17,098 to 244,700 against both.
`ReadDirNames` ~ `ListDirectory` ranks 706 (UniXcoder) to 2594 (granite);
`DecodeAttr` ~ `GetStub` 931 (UniXcoder) to 5036 (granite). UniXcoder is the
best model on these hard pairs and still puts them behind hundreds of
one-liners and test scaffolds.

Likely why (not tested): in a corpus of 1367 mostly small functions, a
sentence-embedding vector puts every `return StrCat(...)` helper next to every
other one, and a reimplementation of a loop with different error handling
lands among a thousand neighbours.

## Use a: rule retrieval per hunk

Query: the reviewed range of a finding, with 6 lines of context (at most 60
lines), as it stood at the reviewed commit (`data/use_a_queries.jsonl`, derived
by `bazel run //tools/embeddings:derive_queries`; the commit and how it was
chosen are per row in `data/use_a_rows.tsv`), preceded by its file path.
Corpus: the 505 rule files (title and body). A row is a **hit at K** when one
of the rules its `rule` column names is among the K best. 217 of the 301 rows
name only a docs/style.md section (`1.9`, `2`, `1.2`), so every rule of that
section counts (11 for 1.9, 21 for 2, 25 for 1.2): a lenient test the same for
every method. A random ranking scores 15.0% at K=10 and 35.1% at K=30.

Baseline: BM25 over the rule text (k1 = 1.2, b = 0.75) scaled to 1 per query,
plus 0.5 for a file-class match (C++, Python, shell, Bazel, Markdown against
the classes a rule's text mentions; 0.5 for a rule that names none) plus 0.5
times `1 - 0.5^n` for the `n` backticked tokens of the rule found in the code.
Models: cosine. Hybrid: reciprocal rank fusion (constant 60) of the baseline's
and the model's rankings. These weights were fixed before any result.

| Method | recall@10 | recall@30 | @30, rows naming a rule file (84) | @30, section rows (217) |
|---|---|---|---|---|
| BM25 only | 118 (39.2%) | 192 (63.8%) | 39.3% | 73.3% |
| file glob and tokens only | 128 (42.5%) | 189 (62.8%) | 38.1% | 72.4% |
| **baseline (all three)** | **129 (42.9%)** | **204 (67.8%)** | 44.0% | 77.0% |
| granite-embedding-30m | 147 (48.8%) | 205 (68.1%) | 44.0% | 77.4% |
| granite + baseline | 144 (47.8%) | 218 (72.4%) | 45.2% | 82.9% |
| unixcoder-base | 114 (37.9%) | 193 (64.1%) | 40.5% | 73.3% |
| unixcoder + baseline | 115 (38.2%) | 211 (70.1%) | 44.0% | 80.2% |
| bge-small-en-v1.5 | 138 (45.8%) | 205 (68.1%) | 44.0% | 77.4% |
| bge-small + baseline | 128 (42.5%) | 226 (75.1%) | 46.4% | 86.2% |

Out of 301 rows. The margin (recall@30 up 10 points) needs 235 hits; the best
hybrid has 226 (+7.3 points, 22 more rows); granite's hybrid +4.6, UniXcoder's
+2.3. Against the 273 rules outside the Google stubs the figures move by under
2 points (baseline 67.8%, bge-small hybrid 75.4%, granite hybrid 73.1%). A
model alone does not beat the baseline at K=30 (68.1% and 64.1% against 67.8%)
and beats it at K=10 only by 3 to 6 points on a measure with a standard error
of about 2.8 points (301 rows); UniXcoder, the code model, is the worst of the
three, as the survey's CoIR table (granite 47.0, bge 45.8, UniXcoder 37.3)
would have it. The code model does not help on code hunks.

**The rows that decide.** At K=30, bge-small finds 43 rows the baseline misses
and the baseline finds 42 the model misses (granite 40 against 39, UniXcoder 35
against 46): the two sides differ, which is why the hybrid gains, but neither
dominates. The model-only rows are mostly comment hunks: 15 of bge's 43 and 15
of granite's 40 are rows whose rule is in section 1.9 (comments; `r041`, `r046`,
`r064`, `r065`, `r088`, `r105`), and the reviewed lines are `//` comments in a
header; the baseline has no trigger for "this hunk is prose about code". The
baseline-only rows are the ones with a distinctive token or rule name: `r075`
(`char *` for strings, `style/no-char-pointer-strings`), `r078`
(`style/matchers-over-booleans`), `r148` (`style/locals-non-const`), `r069` (no
in-band sentinels) and the Markdown rows `r110`, `r152`, `r153`. A comment-hunk
trigger (a hunk that is mostly `//` lines retrieves the section 1.9 rules) is
deterministic, would capture the first group and is the cheap next experiment;
it was not tried here because choosing it after seeing these rows would tune the
baseline on the test.

**Limits.** The reviewed commit is a recovery, not a record (the table has
only a step and a date), so up to a day of later commits can shift the lines;
136 rows with a rule cell that names no current rule (`silent`, `step spec`,
`H1 (25.83 round 3)`, renamed rules) and 61 whose code was not recoverable are
left out; 301 rows is a small sample (a 95% interval of about +-5 points on any
recall).

## Use c: rule paraphrases

The known paraphrases are the 36 questions of `docs/rules/checklist-*.md` that
link a rule file, each of which restates the rules it links in one clause (66
pairs); the link markup is removed before a question is compared. The
population in which a restatement would be a defect is `.claude/**/*.md` and
`CLAUDE.md` (104 units). A method scores a unit against a rule as its best
match among the rule's units. Baseline: the mean of the IDF-weighted cosine of
word 1-2-grams and of character 4-grams. The threshold is the score that
catches 90% of the known pairs (60 of 66) and, separately, all of them. A false
positive is a population pair at or above it whose unit does not link the rule
and that I did not label `restates`; the best 30 of each method's flagged pairs
were read (64 distinct pairs, `data/use_c_adjudication.tsv`).

| Method | Linked rule is top-1 / top-5 of 36 | Flagged at the 90% threshold | In its best 30: false / restating | Flagged at the 100% threshold |
|---|---|---|---|---|
| IDF n-gram overlap | 27 / 36 | 777 | **22** / 8 | 6801 |
| granite-embedding-30m | 26 / 36 | 1100 | 24 / 6 | 13,728 |
| unixcoder-base | 27 / 35 | 7008 | 21 / 9 | 18,272 |
| bge-small-en-v1.5 | 26 / 34 | 3136 | 18 / 12 | 24,041 |

No method meets "2 or fewer false positives": the n-gram baseline itself has 22
in its best 30, and a model's flagged set is 1.4 to 9 times the baseline's.
The models do not beat n-grams at finding the known paraphrases either (top-1
26 or 27 of 36 for all four; they tie at the 90% threshold by construction and
the models flag more at 100%). What the flagged pairs are: mostly a skill or
agent that is the home of a procedure which uses a rule (`process/agent-report`
against "the report it ends with", `process/delegate-down` against the foreman
skill), which shares the subject and none of the sentence. The restatements
the best 30 do contain are real: the Abseil
sentence copied into four agent files (`style/reach-for-abseil`), the foreman
prompt checklist's "no timers or retry loops" (`style/no-retry-loops`), the
dashboard-upload skill's "do NOT work around the denial"
(`process/stop-on-denial`), the style reviewer's quoted russ words
(`process/style-review-decides`), the quota commands
(`process/live-quota-readings`). The n-gram score finds them as well (8 of
its best 30, counting the Abseil sentence four times): a reader of the top 30
of either method sees the same few.

**Limits.** The known pairs are checklist questions written to echo their
rule's title, which favours word overlap over meaning; the historical
restatements the survey suggested taking from `git log -S` were not used. The
labels are one reader's.

## What this does not show

- A better embedding model, a fine-tuned one, or a trained pair classifier is
  not tested; nor are the bigger or longer-context models of the survey's list
  (jina-embeddings-v2-base-code, codesage-small-v2).
- Use 0 says nothing about AST or IR engines (above); use a nothing about a
  rule-to-hunk step with an LLM in it.
- Uses b, d, e and f were not part of this probe.
- `pip.parse`'s packages are not in `tools/sbom/pins.json` (that table lists
  `bazel_dep`s and `http_file`/`http_archive` pins); the SBOM does not see
  torch or transformers. A follow-up if the packages stay.

## Reproducing

These commands need the model half, which is not on main (see Verdicts and
"Restoring the model runs" below).

`bazel run //tools/embeddings:benchmark` (about 2.5 hours on a loaded 8-core
host; vectors are cached under `bazel-bin/`, so re-labelling is seconds),
`--uses=0`, `a` or `c` for one use, `--no-embeddings` for the baselines.
`bazel run //tools/embeddings:derive_queries` regenerates the use a data.
`bazel test //tools/embeddings:all` runs the unit tests and checks the lock.

## Restoring the model runs

The model half is kept in git, not on main: branch `probe-25.27-exp`, tip
`ae0816b1` (the five commits on `71f9842a`, the last of them "tools/embeddings:
say where the chosen constants come from"). It is also in a bundle,
`~/.cache/dcfs/embeddings-25.27-exp.bundle` (verify it with
`git bundle verify`). To restore it for a rematch, in a checkout of main:

```text
git fetch ~/.cache/dcfs/embeddings-25.27-exp.bundle probe-25.27-exp
git worktree add --detach /tmp/opencode/embeddings-restore ae0816b1
```

Run the commands above in that worktree, not in the main checkout: they
rewrite `results/` and need `MODULE.bazel` from `ae0816b1`. The rematch that
this restore is for is follow-up F57: the duplicate-code question (use 0)
against the AST and IR engines, which reuses `use0.py`, `cpp_funcs.py` and the
labels in `data/use0_adjudication.tsv`.
