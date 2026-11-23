# F1228: a Markdown formatter, required to land

Row F1228's proposal, by Church with Hopper (tooling). russ answered the row's
question, 2026-11-22, asked by Main: "Yes, with a formatter", the option "Church
and Hopper propose a formatter that fills paragraphs mechanically, keeping code
spans and links whole, with its cost: the tool, the first-run diff across the
tree, and where it runs (repo_shape, land, or an author command). You decide
after seeing the cost." On the first version of this note he decided,
2026-11-22, asked by Main: "Does Google have a formatter? I want to use their
tech whenever possible. It should be compatible with our style rules. If the
formatter changes other things that's ok since it will be consistent. Run it
across all files and require it to land".

Main's plan for that answer (2026-11-22, not russ's words): use Google's
formatter if it is compatible with
[Markdown style](/docs/rules/style/markdown-style.md), listing any conflict for
russ; else the best compatible formatter that breaks no content, with our own
C++ tool as the fallback. Changes of syntax are fine when they are consistent;
a change of what a page says or shows is breakage. The formatter runs across
all files once, at a quiet moment, every open branch rerunning it on its side,
and from then on a `merge_lane` gate requires it on every land, its per-land
cost measured.

Today Markdown style sets an 80-column maximum and no fill. A fill rule says
more: each paragraph's lines are as full as the maximum allows. Judged by eye,
that cost row F1223's rounds 3 and 4 and row F1222's round 13 seat findings
measured at 75, 78 and 80 columns (Main's ruling, 2026-11-22, refuted them; the
records are under `docs/plan/review-findings/`). A formatter makes the fill a
property of the tool's output instead of a reviewer's count.

## The answer

Google publishes no Markdown formatter. Of the formatters that exist, Prettier
and dprint change what pages say, and mdformat, which changes none, conflicts
with two of our rules. So the formatter is our own fill-only tool in C++, the
fallback, which has no conflict with our rules and changes no rendered page.

| Candidate | First-run diff (files, lines) | Rendered HTML changed | Breaks content | Conflicts with our rules | How it gets into the build |
|---|---|---|---|---|---|
| A Google formatter | none published | | | | |
| Our own fill-only tool, in C++ | 724, 126669 | 0 files | no | none | a `cc_binary` |
| mdformat | 976, 135640 | 0 files | no | two, below | a new `py_binary` |
| Prettier | 818, 145572 | 5 files | yes | | Node.js and npm |
| dprint with its Markdown plugin | 736, 128755 | 5 files | yes | | a pinned binary and plugin |

## Does Google publish a Markdown formatter?

No. A web fetch of my own was refused on 2026-11-22 by agent_guard's
admission (the Claude week ahead of its pace line), so the reading went
through foreman to the survey role's pick (OpenCode, `yubaba/qwen3.8-27b`,
read-only, with web tools). Its report, transliterated to ASCII, is
`captures/google-survey.txt`; each
quote below was checked against the text its fetches returned
(`worker.jsonl` of the run), not taken from the report alone.

- [Google's Markdown style guide](https://google.github.io/styleguide/docguide/style.html)
  says "Markdown content follows the residual convention of an 80-character
  line limit." and, of list numbering, "This is no longer applicable now that
  the auto-formatter can keep the real numbers up to date." The auto-formatter
  is named nowhere, and no link leads to it: it is Google's internal tool, and
  whether it is published is not settled by any page read.
- The [docguide directory](https://github.com/google/styleguide/tree/gh-pages/docguide)
  holds prose only (`README.md`, `READMEs.md`, `best_practices.md`,
  `philosophy.md`, `style.md`), and
  [best practices](https://google.github.io/styleguide/docguide/best_practices.html)
  names no formatter.
- `github.com/google/mdformat` and `github.com/google/markdown` returned 404.
- A search of `github.com/google` for a Markdown formatter found
  [vim-codefmt](https://github.com/google/vim-codefmt), whose Markdown
  formatter is "Markdown (prettier)", that is Prettier, not a Google tool, and
  [keep-sorted](https://github.com/google/keep-sorted), which sorts lines.
- Bazel's docs ([contributing](https://bazel.build/contribute/docs)) are MDX
  "built and hosted on Mintlify"; the contribution workflow says only "CI runs
  a docs validation check." `github.com/bazelbuild/bazel/tree/master/site`
  returned 404.
- [yamlfmt](https://github.com/google/yamlfmt) formats YAML ("This tool is not
  yet officially supported by Google.") and
  [buildtools](https://github.com/bazelbuild/buildtools)' buildifier formats
  BUILD files; neither formats Markdown.
- [mdformat](https://github.com/hukkin/mdformat) is hukkin's, "an opinionated
  Markdown formatter"; its page states no Google affiliation.

Not read: the three pages that returned 404, and g3doc's own tooling, which is
internal to Google.

## The candidates

The external candidates' options were read from the packages themselves, by
the same refusal: each tool's `--help` and the configuration it resolves stand
in for its web pages.

- **Prettier** 3.10.1 (npm). `prettier --help`:
  "`--prose-wrap <always|never|preserve>` How to wrap prose. Defaults to
  preserve." and "`--print-width <int>` The line length where Prettier will try
  wrap." With `--prose-wrap always` it also folds each long `index_text:` of a
  rule's front matter into a multi-line YAML value;
  `--embedded-language-formatting off` keeps front matter as it is, and the
  table uses that run. It breaks content in 5 files, with filling off as well
  (`captures/prettier-html.txt`): it rewrites the `*` of `*emphasis*` as `_`,
  so where a line's two `*` were wildcards that CommonMark took for emphasis
  (`MS_*, ... XATTR_*` in `docs/plan/phases/25-style-convergence.md`) the
  source becomes `MS__, ... XATTR__`, and it splits a `$$` display block of
  `docs/plan/notes/routing-survey-2026-10-24.md` into two paragraphs.
- **dprint** 0.65.0 with `@dprint/markdown` 0.29.0 (a single binary that loads
  the plugin as WebAssembly). `dprint output-resolved-config` lists every
  option; the runs set `"textWrap": "always"`, `"lineWidth": 80`,
  `"wrapCodeSpans": false`, asterisk emphasis and strong, dash bullets, and
  `"table.skipFormat"`, `"codeBlock.skipFormat"` and `"html.skipFormat"` true.
  It breaks content in 5 files: in a LaTeX block of
  `docs/plan/notes/routing-survey-2026-10-24.md` it reads `_M` as emphasis and
  writes `*M`, and in the other four it strips the indentation that all of a
  fenced block's lines share, which shifts the diagram of
  `docs/rules/design/write-through-phases.md` and changes a quoted capture in
  `docs/plan/notes/alpine-mirror-drops-2026-11-16.md`.
- **mdformat** 1.0.0 with mdformat-gfm 1.0.0 and mdformat_frontmatter 2.2.0
  (pip). `mdformat --help`: "`--wrap {keep,no,INTEGER}` paragraph word wrap mode
  (default: keep)", "`--number` apply consecutive numbering to ordered lists"
  and "`--compact-tables` do not add padding to table cells". It validates that
  its output renders the same HTML, and no rendered page changed; it keeps code
  spans and links whole. Its other changes are consistent (thematic breaks
  become a row of 70 underscores, link definitions move to the end), which
  russ's answer allows. It conflicts with two rules:
  - It turns the tree's 44 indented code blocks into fences with no language,
    which [Markdown style](/docs/rules/style/markdown-style.md) refuses ("fenced
    code blocks with the language declared", checked by `markdown_form`).
    Fencing those 44 blocks first, each with its language, would remove this
    conflict without changing the rule.
  - It is Python, so wiring it in means a `py_binary`, which
    [freeze Python](/docs/rules/style/freeze-python.md) refuses: "a new
    `py_binary` or `py_library` fails". This one only russ can lift.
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
  tool's tests start from them. It changes nothing but line breaks, so it
  conflicts with no rule; what it leaves (a long link, a long code span) is
  what `long_lines` already lists.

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
whitespace collapsed; `htmldiff.py` (`captures/htmldiff-script.txt`) shows a
file's differences. The `-keep` runs are the same tool with filling off, so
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
copy the quoted scripts there without their headers (every line through the
first `---`), and run the header's command.

## The gate

From the first run on, `merge_lane` refuses a land whose range leaves a
Markdown file unformatted, the way it refuses a bad commit subject today
(`gates` in `tools/agents/merge_lane.py`, beside `commit_subjects.sh`):

- **What it checks.** The Markdown files that `old..tip` adds or modifies, as
  `tip` holds them, less generated pages (rules_gen writes those from the
  formatted sources) and `captures/` files (byte-exact by rule). It runs the
  tool's check mode on them and refuses with the list of files the tool would
  change. A range that changes no Markdown runs nothing.
- **What the author runs.** `bazel run //tools:md_fill -- FILE...` writes the
  filled text; a branch that the gate refuses runs it and commits.
- **The build.** A `cc_binary` with no new dependency, its tests first, from
  the prototype's cases. How `merge_lane` gets the built binary (built by the
  presubmit run that the premerge record already requires, or by its own
  `bazel run` from the main checkout) is Hopper's to settle before the tool's
  change; the note does not decide it.

**Per land.** `captures/gate.txt` (from `gate.sh`, quoted in
`captures/gate-script.txt`) times the check over the Markdown of the last two
lands, F1223 (5e6e0f9b..74be4dfa) and F1222 (74be4dfa..9b926294), process
start included, under whatever load the machine had. It is reported and not
deciding, by [deciding measures](/docs/rules/style/deciding-measures.md):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/gate.txt
5e6e0f9b..74be4dfa, 8 files: own prototype .054609603 s
5e6e0f9b..74be4dfa, 8 files: mdformat --check .560193974 s
74be4dfa..9b926294, 1 files: own prototype .044684986 s
74be4dfa..9b926294, 1 files: mdformat --check .378387388 s
cores 8
```

Under 0.1 s per land for the prototype, against presubmits of 147.5 s (F1222)
and 541.0 s (F1223) in those lands; a C++ tool is no slower. A `bazel run` to
get the binary, if the gate needs one, adds Bazel's own start, which is not
measured here. Over the whole tree, for scale (`captures/times.txt`, from
`times.sh`, quoted in `captures/times-script.txt`):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/times.txt
own prototype (writes) 4.420636266 s
dprint check 4.928489974 s
prettier --check 69.856465365 s
mdformat --check 102.478064117 s
cores 8
```

## The rollout

1. **The tool lands first**, with its tests and the rule text (the fill in
   [Markdown style](/docs/rules/style/markdown-style.md), "the formatter's
   output is the fill", never judged by eye) and the gate in `merge_lane`,
   switched off.
2. **The first run lands at a quiet moment**: Main picks a time with few open
   branches, and the run is one commit of its own, the 724 files filled and
   the 13 generated pages regenerated, reviewed by a render check that
   rendered HTML is unchanged in every file, as `render_check.py` checked
   here. The next land, before any other, names it in `.git-blame-ignore-revs`, which
   `git blame --ignore-revs-file` reads, so blame skips it, and switches the
   gate on.
3. **Every open branch reruns the tool on its side.** Main tells every
   foreman, through its inbox, before the first run lands: on its next rebase
   a branch takes its own side of each conflicting Markdown file and runs
   `bazel run //tools:md_fill` over the files it changes. The gate refuses a
   branch that did not, so none lands unformatted.

## What russ decides

Nothing, unless russ wants an external formatter over our own. The pick, our
own tool, conflicts with no rule. The one external formatter that breaks no
content, mdformat, needs an exception to
[freeze Python](/docs/rules/style/freeze-python.md) to come in as a pinned
third-party `py_binary`; its other conflict, fences with no language, goes away
by fencing the tree's 44 indented code blocks first.
