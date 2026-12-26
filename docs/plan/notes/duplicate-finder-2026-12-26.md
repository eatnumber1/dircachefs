# Finding duplicate C++: what was measured (2026-12-26)

Russ, 2026-12-26: "I still want robust duplicate code finding tooling, but
just for C++". The repository had two finders in Python: the one of
`tools/embeddings` (runs of equal tokens, and before that embedding models)
and the one of `tools/dedup` over LLVM's `llvm-sim`. Both are gone. The one
that is left is C++:

```bash
bazel build --config=remote //tools/dedup:similar_functions_all
```

It writes `similar_functions_all.txt`: the families of similar functions of
`//dcfs`, `//bedrock` and `//bench`, the largest shared code first. It is a
report, not a check: nothing fails when a new copy appears.

## How it works

Clang says where each function begins and ends and gives its tokens
(`tools/dedup/defined_functions.cc`), so a macro, a template or a lambda
cannot confuse it. Names and literals become one token each, so a copy with
renamed variables is still a copy. Every run of 10 equal tokens is hashed and
winnowed with a window of 5, so two functions that share 14 tokens in a row
share a fingerprint. Two functions are a pair when at least 60% of the
smaller one, 40 tokens or more, is found in the other. Functions that pairs
join, one with the next, are printed as one family.

## What it was measured against

The truth is the hand-labelled list of
[the embeddings benchmark](embeddings-benchmark-2026-10-24/README.md), whose
data stays: 23 pairs marked duplicate and 25 marked as one pattern. Of the
23, 10 still exist as two functions; the others were merged since. Five more
copies were found by hand in this measurement.

| Finder | Labelled duplicates found, of 10 | Copies found by hand, of 5 | Size of the report |
| --- | --- | --- | --- |
| C++, these settings | 9 | 5 | 64 families of 998 pairs |
| `llvm-sim` over optimized code | not scored apart, see below | not scored apart | 7,905 groups, 12.5 MB |

Of the 25 pairs that only follow one pattern it reports 3. The tenth pair,
`ChildrenComplete` and `IsDirComplete`, is no copy any more: 72 tokens
against 31.

The 25 largest groups of `llvm-sim` that hold functions of ours and that the
C++ finder rated below 50% were read by hand. The real copies among them
(`RecordRelinked` and `RecordNamedRemoved`; `EntryForAttr`,
`EntryAfterPhase2` and `SubvolumeEntry`; `ReadFileBeneath` and
`ReadProcFile`) are found once similarity is measured against the smaller
function, which it now is. The rest was library code inlined twice. So
`llvm-sim` found no copy that the C++ finder misses.

## Its limits

- A family can chain: the wrappers of the system calls are one family of 76
  because each resembles the next, and a few unrelated functions hang on it.
- A copy whose statements were put in another order, or a function under 40
  tokens, is not found.

## A copy it found

`ReadFileBeneath` in `dcfs/backing.cc` and `ReadFileAt` in
`dcfs/umount_helper.cc` have the same 74 tokens.

## LLVM's IR embeddings, measured (F132)

`llvm-ir2vec` of LLVM 22.1.8, the one candidate the
[survey](ir-embeddings-survey-2026-11-02.md) left, finds fewer of the known
copies than the C++ finder and showed no copy worth a third engine. It is not
adopted, and `third_party/llvm/extract.py` goes on leaving it out.

It gives each function a vector of 75 numbers, the weighted sum of one vector
per opcode, type and operand kind, from the vocabulary in LLVM's source
(`seedEmbeddingVocab75D.json`). Measured on main at 564de9e10, over the
functions of 40 tokens or more that the C++ finder compares, with the build's
own flags at `-O0`, `-O2` and `-O2 -fno-inline`, in both of its kinds
(symbolic and flow-aware), and by the angle between two vectors and by their
distance over the longer one. The C++ finder reports 999 pairs, so the
999 nearest pairs are taken here too:

| Finder | Labelled duplicates, of 10 | Copies found by hand, of 5 |
| --- | --- | --- |
| C++ | 9 | 3 |
| `llvm-ir2vec`, `-O2` (all four ways) | 9 | 2 |
| `llvm-ir2vec`, `-O2 -fno-inline`, the best way | 6 | 2 |
| `llvm-ir2vec`, `-O0`, the best way | 8 | 0 |

The first table of this note gives the C++ finder all five. At 564de9e10 its
report does not have `SubvolumeEntry` with `EntryForAttr` or with
`EntryAfterPhase2`; `llvm-ir2vec` at `-O2` has the first of the two, the one
hand-found copy that it finds and the C++ finder does not.

The three it misses at `-O2` are `RecordRelinked` with `RecordNamedRemoved`,
and `EntryAfterPhase2` with `EntryForAttr` and with `SubvolumeEntry`: the
functions of each differ in size by half or more. At `-O2` it sees
875 of the 1,121 functions, as the others are inlined away.

The 25 nearest pairs that the C++ finder does not put in one family (`-O2`,
flow-aware, by angle) were read by hand. 24 are one pattern with different
content: system call wrappers, and functions that only open a transaction,
whose vectors are equal whatever the transaction does, because the work is in
a lambda, another function. One is a copy in the loose sense: `ListHeldMounts`
of `dcfs/migrate.cc` reads one column into a vector, as
`ListHeldMutationRows` of `dcfs/metadata_cache.cc` does.

Two runs on one machine gave the same bytes. Other CPUs were not tried. The
aspect that made the IR and the scripts that compared the vectors were not
kept; the old `tools/dedup/ir.bzl`, before 2369e49af, makes the same IR.
