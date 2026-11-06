# Recurring review-finding classes (F552, 2026-11-06)

Researched by: gemini-3.8-flash-high (read-only run F552)
Fact-checked by: claude-sonnet-5-5 (Backus re-counted with awk over
`docs/plan/review-findings.tsv`, 1510 lines)

Gemini classed 242 of 1505 rows into 25 classes and left the rest unclassed
(the column of 351 rows marked `could` is the work for the next pass). My
independent counts agree with its top classes within a few rows: plan-step
numbers 24 (Gemini 25), lines over a column limit 34 (33), dead or unused
code 20 to 33 depending on the pattern, kernel citation form 13 to 18.

| Class | Rows | Has a check? |
|---|---|---|
| Dead or unused code | 33 | no (compiler and clang-tidy cover part) |
| Line over 80 columns (72 in commits) | 33 | `repo_shape:long_lines`, prose, Python, shell and Bazel only |
| Plan-step number in a comment | 25 | `repo_shape:step_numbers_in_comments` |
| Kernel citation missing version or line | 18 | none (`kernel-citation-form`) |
| Number without a cited source | 18 | none |
| Commit body missing a `Failing first` section | 14 | none |
| Rule prose restated instead of linked | 12 | partly (`agent_file_attributions`) |
| Cited file, symbol or link does not exist | 9 | none (`cite-by-symbol`) |

## The two top classes recur after their checks landed

`step_numbers_in_comments` landed 2026-10-23 and `long_lines` 2026-10-18, yet
rows continue to 2026-11-05 and 2026-11-04. The rows after the checks show
the gaps (finding line numbers in `review-findings.tsv`):

- The step-number check skips Python docstrings ("a docstring is a string,
  not a comment"): lines 994, 995, 996 and 1273 are module docstrings.
- Its pattern does not match `F207-w2` or `F207.2` (lines 1272, 1273).
- `long_lines` holds only prose, Python, shell and Bazel files: lines 1336
  (`.cfg`) and 1403 (`.txt`) are other kinds. Lines 1402 and 1471 are in
  markdown the check covers, so those two came from a review before the
  check ran on the branch: the linter must run before any review.

## Next rows

1. Step-number check: docstrings and `F<number>` forms.
2. Line-length check: `.txt`, `.cfg`, `.tla`, `.tsv`, commit bodies.
3. `kernel-citation-form` and `cite-by-symbol` (path:line, dead targets) in
   the doc linter, F554.
4. A second Gemini pass over the 351 `could` rows to classify them.
