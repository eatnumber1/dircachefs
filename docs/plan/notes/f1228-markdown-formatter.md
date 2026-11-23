# F1228: a Markdown formatter that fills paragraphs

Row F1228's proposal, by Church with Hopper (tooling). russ answered the row's
question, 2026-11-22, asked by Main: "Yes, with a formatter", the option "Church
and Hopper propose a formatter that fills paragraphs mechanically, keeping code
spans and links whole, with its cost: the tool, the first-run diff across the
tree, and where it runs (repo_shape, land, or an author command). You decide
after seeing the cost." This note is that proposal; no rule text comes before
russ decides on it.

Today [Markdown style](/docs/rules/style/markdown-style.md) sets an 80-column
maximum and no fill. A fill rule says more: each paragraph's lines are as full
as the maximum allows, so a line that could take the next word is wrong. Judged
by eye, that cost row F1223's rounds 3 and 4 and row F1222's round 13 seat
findings measured at 75, 78 and 80 columns (Main's ruling, 2026-11-22, refuted
them; the records are under `docs/plan/review-findings/`). A formatter makes the
fill a property of the tool's output instead of a reviewer's count.

## The choice

| Candidate | First-run diff (files, lines) | Other syntax changed | Rendered HTML changed | How it gets into the build |
|---|---|---|---|---|
| Our own fill-only tool, in C++ | 724, 126669 | none | 0 files | a `cc_binary` |
| dprint with its Markdown plugin | 736, 128755 | 48 files | 5 files | a pinned binary and plugin |
| Prettier | 818, 145572 | 245 files | 5 files | Node.js and npm |
| mdformat | 976, 135640 | 488 files | 0 files | a new `py_binary` (refused) |

The proposal is our own tool. It is the only candidate whose first run changes
nothing but line breaks, and the only one that keeps every rendered page and
every quoted capture as it is. The rest of this note is the measurement behind
the table, what each candidate does to the parts of a file that must stay whole,
where the tool runs and what it costs.

## The candidates

The external candidates' docs were read from the packages themselves: a web
fetch was refused on 2026-11-22 by agent_guard's admission (the Claude week
ahead of its pace line), so each tool's `--help` and the configuration it
resolves stand in for its web pages.

- **Prettier** 3.10.1 (npm). `prettier --help`:
  "`--prose-wrap <always|never|preserve>` How to wrap prose. Defaults to
  preserve." and "`--print-width <int>` The line length where Prettier will try
  wrap." With `--prose-wrap always` it also reformats YAML front matter, folding
  each long `index_text:` into a multi-line YAML value, which rules_gen does not
  read; `--embedded-language-formatting off` keeps front matter as it is, and
  the table uses that run. Its other changes cannot be turned off: tables padded
  to aligned columns, `*emphasis*` rewritten as `_emphasis_` and quote and list
  markers re-spaced.
- **mdformat** 1.0.0 with mdformat-gfm 1.0.0 and mdformat_frontmatter 2.2.0
  (pip). `mdformat --help`: "`--wrap {keep,no,INTEGER}` paragraph word wrap mode
  (default: keep)", "`--number` apply consecutive numbering to ordered lists"
  and "`--compact-tables` do not add padding to table cells". It validates that
  its output renders the same HTML (its `--no-validate` turns that off), and its
  runs changed no rendered page, but it rewrites syntax in 488 files even with
  those options: thematic breaks become a row of 70 underscores, link
  definitions move, and indented code blocks become fences with no language,
  which `markdown_form` refuses. Wiring it in means a `py_binary`, which
  [freeze Python](/docs/rules/style/freeze-python.md) refuses.
- **dprint** 0.65.0 with `@dprint/markdown` 0.29.0 (a single binary that loads
  the plugin as WebAssembly). `dprint output-resolved-config` lists every
  option; the runs set `"textWrap": "always"`, `"lineWidth": 80`,
  `"wrapCodeSpans": false`, asterisk emphasis and strong, dash bullets, and
  `"table.skipFormat"`, `"codeBlock.skipFormat"` and `"html.skipFormat"` true,
  and it has ignore comments (`"ignoreDirective": "dprint-ignore"`). Even so it
  changes rendered HTML in 5 files: in a LaTeX block of
  `docs/plan/notes/routing-survey-2026-10-24.md` it reads `_M` as emphasis and
  writes `*M`, and in the other four it strips the indentation that all of a
  fenced block's lines share, which shifts the diagram of
  `docs/rules/design/write-through-phases.md` and changes a quoted capture in
  `docs/plan/notes/alpine-mirror-drops-2026-11-16.md`.
- **Our own tool**, measured through a prototype of its algorithm
  (`captures/fill-script.txt`; a one-off script is quoted, not checked in, as
  freeze Python says). It refills only paragraph text, greedily to 80 columns,
  and copies everything else as it is: front matter, fenced and indented code,
  tables, HTML, headings, link definitions, thematic breaks, GitHub alert
  markers (`> [!NOTE]`) and lines ending in a hard break. A paragraph is a run
  of prose lines under one container (a list item's hanging indent or a quote's
  `>`). A code span and a link are each one token, so neither is ever split, and
  a token that would open a block at the start of a line (a list marker such as
  `12.`, a `#`, a `>`, a `|`) takes the word before it down to the next line
  instead. It reads blocks as CommonMark does: a line that can interrupt a
  paragraph (a non-empty list item, a heading, a fence, a quote, an HTML block
  of types 1 to 6) ends it, and any other line continues it, a line starting
  with `<` included. Its earlier versions, run on the tree, changed rendered
  HTML in 2 files, merged an alert marker into its text, and took a line
  starting `<always|` for an HTML block, leaving a paragraph of this note
  unfilled with a code span split across two lines, which repo_shape's
  split-span check caught. The quoted prototype fixes all three, and the C++
  tool's tests start from them.

cmark and pandoc were not measured: neither is installed here and their docs
could not be fetched, so what their wrapping keeps is open; either would be a
new pinned dependency.

## The measurement

`captures/run.txt` is one run of `run.sh` (quoted in `captures/run-script.txt`),
which archives main at b41ac30b0 into a scratch repository, lists its Markdown
files less the 23 generated pages (those with rules_gen's marker) and
`captures/` files, runs each candidate in its own clone, and counts with
`measure.py` and `render_check.py` (quoted beside it; every capture header names
its script's sha256). "Lines" is lines added plus lines deleted, as
`git diff --numstat` counts them. "Wrap-only" files are those whose words,
whitespace collapsed, did not change. "Rendered HTML" is markdown-it-py's
CommonMark renderer with tables and strikethrough, front matter cut off,
whitespace collapsed. The `-keep` runs are the same tool with filling off, so
they show the tool's syntax changes alone:

```capture=docs/plan/notes/f1228-markdown-formatter/captures/run.txt
prettier: files in scope 1011, changed 818 (docs/plan 283, docs/rules 445, other 90), lines added+deleted 145572
  wrap-only files 573, files with other changes 245
prettier-keep: files in scope 1011, changed 321 (docs/plan 213, docs/rules 48, other 60), lines added+deleted 20919
  wrap-only files 78, files with other changes 243
mdformat: files in scope 1011, changed 976 (docs/plan 283, docs/rules 603, other 90), lines added+deleted 135640
  wrap-only files 488, files with other changes 488
mdformat-keep: files in scope 1011, changed 578 (docs/plan 218, docs/rules 296, other 64), lines added+deleted 12638
  wrap-only files 96, files with other changes 482
dprint: files in scope 1011, changed 736 (docs/plan 281, docs/rules 377, other 78), lines added+deleted 128755
  wrap-only files 688, files with other changes 48
dprint-keep: files in scope 1011, changed 174 (docs/plan 111, docs/rules 46, other 17), lines added+deleted 3294
  wrap-only files 133, files with other changes 41
own: files in scope 1011, changed 724 (docs/plan 276, docs/rules 370, other 78), lines added+deleted 126669
  wrap-only files 715, files with other changes 9
```

The 9 files of the own tool's "other changes" are a count's artefact: in each, a
quote's `>` prefix moved with the words of a refilled quote, which the
whitespace-collapsed comparison counts as a change of text. Their rendered HTML
is unchanged, as is every file's:

```capture=docs/plan/notes/f1228-markdown-formatter/captures/run.txt
own: changed 724, front matter changed 0, rendered HTML differs 0
own, second run: files changed 0
own, then rules_gen --write: 13 generated files, 17555 lines
```

So the first run of our own tool is 724 source files and 13 generated pages,
which `rules_gen --write` regenerates from the filled sources. A second run
changes nothing. To repeat the measurement, install the versions named in
`captures/run.txt` under `.review/f1228/` (`py/venv` and `npm/node_modules`),
copy the four quoted scripts there without their headers (every line through the
first `---`), and run the header's command.

## What the first run costs beyond its lines

- **Open branches.** Every branch that touches one of the 724 files conflicts
  with the first run. Since the tool is deterministic, a branch resolves by
  taking its own side and running the tool again, but that is still one rebase
  per open branch, so the first run lands when few branches are open, and on its
  own commit.
- **Review.** A fill-only diff needs no reading line by line: the rendered HTML
  of every file is the same, which the landing change checks mechanically, as
  `render_check.py` does here.
- **History.** `git blame` across those paragraphs points at the formatting
  commit; `.git-blame-ignore-revs` (read by `git blame --ignore-revs-file`) can
  name it.

## Where it runs, and its cost per land

(Hopper's part: the build, the gate and the per-land cost; to be confirmed by
Hopper before this note lands.)

- **An author command**, `bazel run //tools:md_fill -- FILE...`, writes the
  filled text; authors and agents run it before they commit.
- **A repo_shape check** fails on a Markdown file in scope that the tool would
  change, the way `long_lines` fails today, with the same per-file list of known
  cases if the first run is staged. repo_shape already runs in land's presubmit,
  so this adds no new gate.
- **The build**: a `cc_binary` with no new dependency. dprint would be a pinned
  binary and a pinned plugin; Prettier needs a Node.js toolchain in Bazel;
  mdformat a `py_binary`.

**Per land.** The wall time of each candidate over all 1011 files on this
machine, under whatever load it had, is in `captures/times.txt` (from
`times.sh`, quoted in `captures/times-script.txt`), reported and not deciding,
by [deciding measures](/docs/rules/style/deciding-measures.md):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/times.txt
own prototype (writes) 4.420636266 s
dprint check 4.928489974 s
prettier --check 69.856465365 s
mdformat --check 102.478064117 s
cores 8
```

A C++ tool reading only the files a range changes adds a fraction of the
prototype's time to a presubmit that took 147.5 s (F1222) and 541.0 s (F1223) in
their lands on 2026-11-22.

## What russ decides

Whether to build our own fill-only tool, with the first run above (724 source
files and 13 generated pages, 126669 lines added plus deleted, no rendered page
changed) and a repo_shape check from then on. If yes, the rule text and the tool
come as one change, with the tool's tests first.
