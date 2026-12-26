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
