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
[Markdown style](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/markdown-style.md), listing any conflict for
russ; else the best compatible formatter that breaks no content, with our own
C++ tool as the fallback. The formatter runs across all files once, at a quiet
moment, every open branch rerunning it on its side, and from then on a
`merge_lane` gate requires it on every land, its per-land cost measured. On
this note's review Main settled the tool (row F1228, Main, 2026-11-22, not
russ's words): no public Google formatter was found, so our own C++ tool; the
note specifies it and gives the evidence for rejecting the others.

Today Markdown style sets an 80-column maximum and no fill. A fill rule says
more: each paragraph's lines are as full as the maximum allows. Judged by eye,
that cost row F1223's rounds 3 and 4 and row F1222's round 13 seat findings,
refuted (Main's ruling, 2026-11-22, on row F1223's round 4, not russ's words).
A formatter makes the fill a property of the tool's output instead of a
reviewer's count.

## The answer

No public Google Markdown formatter was found. Of the formatters that exist,
Prettier and dprint change what pages show, and mdformat, which changes none,
conflicts with two of our rules. So the formatter is our own fill-only tool in
C++, which conflicts with no rule and changes no rendered page and no code
block. The figures below are a prototype's, `captures/fill-script.txt`; the C++
tool is not built yet. "Rendered HTML changed" compares the HTML with its
whitespace collapsed outside `<pre>` and byte for byte inside it, a check shown
to fail on a mangled code block (below, "The measurement").

| Candidate | First-run diff (files, lines) | Rendered HTML changed | Breaks content | Conflicts with our rules | How it gets into the build |
|---|---|---|---|---|---|
| A Google formatter | none found | not measured | not measured | not checked | none found |
| Our own fill-only tool, in C++ | 729, 126571 | 0 files | no | none found | a `cc_binary` on cmark-gfm, pinned |
| mdformat | 976, 135640 | 0 files | no | two, below | a new `py_binary` |
| Prettier | 818, 145572 | 8 files | yes | not checked | Node.js and npm |
| dprint with its Markdown plugin | 736, 128755 | 6 files | yes | not checked | a pinned binary and plugin |

## Is there a public Google Markdown formatter?

None was found. The reading went through foreman to the survey role's pick
(OpenCode, `yubaba/qwen3.8-27b`, read-only, with web tools). Its report,
transliterated to ASCII, is `captures/google-survey.txt`, and the survey's own
words below ("strongly implies", "unknown") are in it. Each quote of a fetched
page is in `captures/fetched.txt`, which prints, from the run's log of its tool
calls, each fetch's URL and status and the quoted words in the text it
returned; the log itself stays outside the repository, so the check is not
reproducible from the repository alone.

- [Google's Markdown style guide](https://google.github.io/styleguide/docguide/style.html)
  says "Markdown content follows the residual convention of an 80-character
  line limit." and, of list numbering, "This is no longer applicable now that
  the auto-formatter can keep the real numbers up to date." The auto-formatter
  is named nowhere and nothing links to it. The survey reads this as "strongly
  implies an internal Google tool" and calls its public status "unknown"; so
  does this note.
- The [docguide directory](https://github.com/google/styleguide/tree/gh-pages/docguide)
  holds prose files only, and `github.com/google/mdformat` and
  `github.com/google/markdown` returned 404.
- A search of `github.com/google` found
  [vim-codefmt](https://github.com/google/vim-codefmt), whose list of formatters
  has "Markdown (prettier)", and
  [keep-sorted](https://github.com/google/keep-sorted), "a language-agnostic
  formatter that sorts lines".
- [Bazel's docs](https://bazel.build/contribute/docs) name only a "hosting and
  navigation layer (Mintlify config, sidebar, PR previews)", and its
  contribution workflow says "CI runs a docs validation check."
  `github.com/bazelbuild/bazel/tree/master/site` returned 404.
- [yamlfmt](https://github.com/google/yamlfmt) "is not yet officially
  supported by Google" and formats YAML;
  [buildtools](https://github.com/bazelbuild/buildtools) is "A bazel BUILD file
  formatter and editor".
- [mdformat](https://github.com/hukkin/mdformat) is "an opinionated Markdown
  formatter" of hukkin's.

Not read: the three pages that returned 404, and Google's internal tooling.

## Why not the others

The runs' options are in `captures/run-script.txt`; what each rejection rests
on is captured:

- **Prettier** 3.10.1 changes rendered HTML in 8 files, with filling off as
  well (`captures/run.txt`). `captures/prettier-html.txt` shows three of them.
  It writes `*` emphasis as `_`, so where two `*` were wildcards that
  CommonMark read as emphasis the source loses them: `MS_*, ... XATTR_*` in
  `docs/plan/phases/25-style-convergence.md` becomes `MS__, ... XATTR__`, and
  `warning_flags_*, external_compile_*` in `docs/plan/log.md` becomes
  `warning_flags__, external_compile__`. In
  `docs/plan/notes/routing-survey-2026-10-24.md` a `$$` renders as a paragraph
  of its own (`<p>$$</p>`) that the base does not have.
- **dprint** 0.65.0 with `@dprint/markdown` 0.29.0 changes rendered HTML in 6
  files, with filling off as well. `captures/dprint-html.txt` shows three: a
  list item's paragraph in `docs/plan/notes/routing-survey-2026-10-24.md`
  becomes a quote and two code blocks; the diagram of
  `docs/rules/design/write-through-phases.md` loses its leading space; and the
  quoted capture in `docs/plan/notes/alpine-mirror-drops-2026-11-16.md` loses
  its leading tabs, so it no longer matches its file.
- **mdformat** 1.0.0 (with mdformat-gfm 1.0.0 and mdformat_frontmatter 2.2.0)
  changes no rendered page and grows no split link or code span
  (`captures/run.txt`); the 13 files whose code blocks it changes are as many
  as hold indented code blocks, and with the HTML the same byte for byte inside
  `<pre>`, what changes there is the block's kind, indented to fenced. It
  conflicts with two rules:
  - It turns every indented code block (25 in 13 files) into a fence with no
    language (`captures/run.txt`: none left, and 44 added lines that are a bare
    fence), which [Markdown style](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/markdown-style.md) refuses
    ("fenced code blocks with the language declared", checked by
    `markdown_form`).
  - It is Python, so wiring it in means a `py_binary`, which
    [freeze Python](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/freeze-python.md) refuses: "a new
    `py_binary` or `py_library` fails".

cmark and pandoc were not measured: neither is installed here
(`captures/tools.txt`: `command -v cmark pandoc` prints nothing and exits 1).

## The tool

`md_fill` does not decide block structure itself. It parses each file with
cmark-gfm, GitHub's fork of the CommonMark reference parser, in C, with its
table extension attached, pinned at release 0.29.0.gfm.14. Of the parser's
nodes it takes the paragraphs and their source ranges
(`cmark_node_get_start_line`, `_start_column`, `_end_line`, `_end_column`).
It rewrites only those ranges, refilling their text, and copies every other
byte of the file as it is. So which lines are a paragraph is CommonMark's
answer (with GitHub's tables) by construction, not a list of ours, and the
render check stays the proof.

- **What is refilled.** A paragraph node's inline text, its words filled
  greedily to 80 columns. Each line after the first starts with the
  paragraph's container prefix (a quote's `>`, a list item's content
  indent). A code span, a link of every form (inline `[t](u)`, reference
  `[t][l]`, collapsed `[t][]`, shortcut `[t]`, an image, link text holding a
  bracket) and an autolink are each one word, never split across lines.
- **What is not.** Everything else, byte for byte: front matter, headings,
  fenced and indented code, HTML blocks, tables, link reference definitions,
  thematic breaks, blank lines, and the container markers before a
  paragraph's first word. A GitHub alert marker, `[!WORD]` alone on the
  first line of a block quote's paragraph (`> [!NOTE]`), is copied as
  written and never joined to the next line; the lines after it are refilled
  as a paragraph of their own. Three kinds of paragraph are copied as written
  too: one holding inline HTML (an `html_inline` node), one holding a hard
  break (a `linebreak` node: a trailing backslash or two trailing spaces),
  and one the next two points name.
- **Where a line may break.** Only before a word where the paragraph,
  refilled with that break and written as the file would then hold it (each
  line with its container prefix, the first after the container markers it
  has), reparses with the file's link reference definitions appended as one
  paragraph in the same containers, with the same inline content as before.
  The definitions are there so that a reference, collapsed or shortcut link
  reads as the link it is; the prefixes, so that a word that opens a block
  only inside its container (a `-` at a list item's content indent) is seen
  to. A word that would open a block at a line's start (`12.`, `-`, `#`, `>`,
  a run of `=`, a fence, `<div>`) therefore never starts one. Each line
  takes the most words that fit in 80 columns and end at an allowed break, so
  a word that cannot start a line moves down with the words before it, as
  many as it takes: a run of such words (`1. 2.`, `> >`, `- -`) moves
  together, and a line is never left empty. A word longer than the line goes
  on a line of its own, which `long_lines` excuses as one unbreakable token.
  When no allowed break falls within 80 columns otherwise (the word to move
  is the line's only word, or the paragraph's first), the paragraph is copied
  as written and the tool names it; the tool never writes a line that
  `long_lines` refuses.
- **What guards the ranges.** Before using a range the tool checks it: start
  at or before end, line numbers inside the file, ranges in order and not
  overlapping; and the range's lines, less their container prefixes, read
  after a first line of the tool's own as that paragraph's continuation (with
  the file's definitions appended), must give that paragraph's inline content
  after the tool's line. A link reference definition cannot interrupt a
  paragraph, so a range that starts on one reads it as text and fails, even
  when nothing uses the definition and the document would reparse the same
  without it. After filling a file the tool reparses it, and the document
  must be the same, node for node, each paragraph's text the same but for
  where its lines break. A paragraph whose range fails its checks, or whose
  refill alone changes the reparsed document, is copied as written and named.
- **What it refuses.** A generated page (one with rules_gen's marker) and a
  file under a `captures/` directory, which are byte-exact by rule: `md_fill`
  names it and exits non-zero without writing.

The guards are there because cmark-gfm's positions are wrong in two shapes,
each reported in an issue (`captures/cmark.txt`, the pages as the survey
fetched them). In commonmark/cmark#660, "a paragraph that directly follows a
link reference definition (no blank line between them) gets a start position
on the definition's line"; it finds in cmark-gfm 0.29.0.gfm.13 "the same bug"
and names its cause, `resolve_reference_link_definitions` in `src/blocks.c`,
which drops the definitions from the paragraph's content and leaves its start
as it was. At the pinned tag 0.29.0.gfm.14 that is still so
(`captures/cmark-src.txt`, from `occurs.py`, `captures/occurs-script.txt`):
the function drops the content with `cmark_strbuf_drop(node_content, ...)`,
the search for `start_line =` finds one assignment in `blocks.c`, in
`make_block`, and `cmark_parse_inlines` numbers the inline lines from
`parent->start_line`. In github/cmark-gfm#400, with "A header row that
interrupts a paragraph", a table header directly under a paragraph line, the
paragraph left above it "has no position".
Neither shape occurs in the tree's Markdown (`captures/shapes.txt`, from
`shapes.py`, `captures/shapes-script.txt`, which finds them by a parse:
markdown-it-py puts each definition in its token stream with its lines, and
the script first finds each shape in planted texts, a definition in a quote
or list item and one over three lines among them):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/shapes.txt
link reference definitions parsed: 238, in 235 files
paragraph directly after a link definition: 0
table header directly after a paragraph: 0
```

**The dependency.** From the fetched pages (`captures/cmark.txt`): the four
position functions are declared in `src/cmark-gfm.h`;
`cmark_parser_attach_syntax_extension` and
`cmark_gfm_core_extensions_ensure_registered` attach the table extension; the
tag reads "Release cmark-gfm version 0.29.0.gfm.14", dated Nov 18, 2026;
`scanners.c` is "pre-generated" and checked in; and its CMake build generates
`config.h` (by `CONFIGURE_FILE`) and an export header (by
`generate_export_header`). The Bazel Central Registry lookups for `cmark`,
`cmark-gfm` and `commonmark` each give 404. Its licence, from `COPYING` at the
tag (`captures/cmark-src.txt`): the library and its tests under "Copyright
(c) 2014, John MacFarlane", "Redistribution and use in source and binary
forms" (BSD-2-Clause); four parts under "Permission is hereby granted" (MIT:
houdini, buffer, utf8, and code of Karl Dubost's); and the spec text,
`test/spec.txt`, under CC-BY-SA 4.0, which is not built; `docs/licenses.md`
gets its row. It is pinned as
[third-party by Bazel](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/third-party-by-bazel.md) requires,
the way `MODULE.bazel` pins `sqlite_src` and `tcl`: fetched by Bazel with an
`http_archive` of the release tag's tarball and its sha256, and
`third_party/cmark_gfm/` holding only what we write for the pin (the BUILD
overlay and config) and a `README.md` with a "Pin" section and an "Updating
the pin" procedure; the code itself is left unmodified
([third-party unmodified](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/third-party-unmodified.md)).
Hopper does that part before the tool's change: the pin, the overlay, and the
headers CMake would generate (`config.h`, the export header, and any other
the tag's CMake files name), written as our own config files beside the
overlay. When a release fixes #400 (pull request #401 proposes a fix; the
note captures neither its page nor its state), the pin moves to it, and the
table test below then expects the paragraph filled.

Its tests start from these cases, one test each before the code, and every
test ends with a second run over its text that changes nothing:

- each link form above kept whole, and a code span kept whole;
- a paragraph holding a reference, a collapsed and a shortcut link, whose
  definitions are elsewhere in the file, filled;
- a word that would open a block at a line's start (`12.`, `-`, `+`, `*`,
  `#`, `>`, a run of `=` or of `-`, a fence, `<div>`), with the refilled text
  reparsing as the same paragraph; and the same where the word to move is the
  line's only word, where it is itself preceded by one (`see 1. 2.`, a long
  first word then `12.`), where two adjacent words both open a block (`1. 2.`,
  `> >`, `- -`), and where it is the paragraph's first word;
- a word that opens a block only inside its container, moved down: a `-` that
  would start a continuation line at a list item's content indent, and a `-`
  that would start a line of a quote's paragraph (`> text` then `> - x`);
- a `> [!NOTE]` marker, kept alone on its line, its text refilled under it;
- a word longer than 80 columns, on a line of its own;
- copied byte for byte: a fence and an indented block inside `>`, each with
  runs of spaces inside its lines; a `<pre>` block with spaced content; a
  `<div>` block with text lines; a table without leading pipes and with
  several body rows; a setext heading of several lines, and one directly
  after a paragraph;
- copied as written: a paragraph with a hard break by a trailing backslash,
  and one by two trailing spaces; a paragraph with inline HTML;
- cmark-gfm's two shapes, each paragraph named and copied as written and the
  rest of the file filled: a paragraph directly after a link reference
  definition that nothing uses, and the paragraph above a table header that
  interrupts it;
- a range that fails its check, named and copied;
- a generated page and a file under `captures/`, each refused and unchanged.

The figures in this note are the prototype's (`captures/fill-script.txt`),
which finds paragraphs by line rules of its own rather than by a parser. On
this tree its output renders as the base did and keeps every code block, so
its diff is the size of the first run's to expect; the C++ tool's first run is
held to the same render and code checks before it lands (below, "The
rollout").

On the tree, the prototype changes 729 files, no rendered page and no code
block, and of the links and code spans that ran over a line break before, 155
and 270, it leaves 1 and 2; in no file did the count of split links or code
spans grow (`captures/run.txt`, from `split_check.py`, which compares counts per
file, not each link or span):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/run.txt
own: changed 729, front matter changed 0, rendered HTML differs 0, code blocks differ 0
```

```capture=docs/plan/notes/f1228-markdown-formatter/captures/run.txt
own: split links 155->1, split code spans 270->2, files where either grew 0
  still split: docs/plan/notes/coverage-fork-artifacts-2026-10-09.md:49 (code span)
  still split: docs/plan/notes/ir-embeddings-survey-2026-11-02.md:149 (link)
  still split: docs/plan/phases/25-style-convergence.md:772 (code span)
```

`captures/still-split.txt` shows the three in the filled text. The link and
the code span of `ir-embeddings-survey-2026-11-02.md` and
`25-style-convergence.md` are in paragraphs copied as written: each holds a
`<` followed by a letter outside its code spans (`<path>` and `<time.h>`). The
code span of `coverage-fork-artifacts-2026-10-09.md` is none to CommonMark:
its second line starts `- true`, a list item that ends the paragraph before
it, in the base as in the filled text; repo_shape's split-span check, which
reads text and not blocks, counts it.

A second run changes nothing, and the 13 generated pages that
`rules_gen --write` then regenerates render as they did:

```capture=docs/plan/notes/f1228-markdown-formatter/captures/run.txt
own, second run: files changed 0
own, then rules_gen --write: 13 generated files, 17465 lines
own, gen.txt: changed 13, front matter changed 0, rendered HTML differs 0, code blocks differ 0
```

## The measurement

`captures/run.txt` is one run of `run.sh` (`captures/run-script.txt`), which
archives main at b41ac30b0 into a scratch repository, lists its Markdown files
less the 23 generated pages (those with rules_gen's marker) and `captures/`
files, runs each candidate in its own clone, and counts with `measure.py`,
`render_check.py`, `split_check.py` and `indented.py` (each quoted beside it;
every script-run capture's header names its script's sha256). Every capture
was made with the lane at 322c5b224, but `red.txt`, `mangle-script.txt` and
`tools.txt` at 8b88be824, `cmark.txt` at e89a2c9dc, and `cmark-src.txt`,
`occurs-script.txt`, `shapes.txt` and `shapes-script.txt` at 89ef9b963; each
header names its commit. The texts
measured are not the branch's (`run.sh` reads main at b41ac30b0, `gate.sh` the
two land ranges below); `split_check.py` imports `tools/repo_shape.py` from the
lane, which this branch does not change. "Lines" is lines added plus lines
deleted, as `git diff --numstat` counts them. "Wrap-only" files are those
whose words, whitespace collapsed, did not change; that count cannot see
spacing, so it decides nothing, and the render and code checks do. "Rendered
HTML" is
markdown-it-py's CommonMark renderer with tables and strikethrough, front
matter cut off, whitespace collapsed outside `<pre>` and kept byte for byte
inside it; "code blocks" compares each indented and fenced block's info string
and content, byte for byte; `htmldiff.py` shows a file's differences.

The render check fails on what it guards. `captures/red.txt` (from `mangle.sh`,
`captures/mangle-script.txt`, run after `run.sh`, whose `base/` it clones)
runs it on a known-bad input: the base with the runs of spaces inside one line
of an indented code block collapsed, its indent and words unchanged:

```capture=docs/plan/notes/f1228-markdown-formatter/captures/red.txt
mangled: changed 1, front matter changed 0, rendered HTML differs 1, code blocks differ 1
  HTML: tools/kernel_bugs/ext4_casefold_tune/README.md
  code: tools/kernel_bugs/ext4_casefold_tune/README.md
```

The `-keep` runs are the same tool with filling off:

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
own: files in scope 1011, changed 729 (docs/plan 276, docs/rules 375, other 78), lines added+deleted 126571
  wrap-only files 720, files with other changes 9
```

So the first run is 729 source files and 13 generated pages, which
`rules_gen --write` regenerates from the filled sources. To repeat the
measurement, install the versions named in `captures/run.txt` under
`.review/f1228/` (`py/venv` and `npm/node_modules`), copy the quoted scripts
there without their headers (every line through the first `---`), and run the
header's command.

## The gate

From the first run on, `merge_lane` refuses a land whose range leaves a
Markdown file unformatted, the way it refuses a bad commit subject today
(`gates` in `tools/agents/merge_lane.py`, beside `commit_subjects.sh`):

- **What it checks.** The Markdown files that `old..tip` adds or modifies, as
  `tip` holds them, read with `git diff --no-renames --diff-filter=AM` so that a
  file renamed and edited counts as added, less generated pages (rules_gen
  writes those from the formatted sources) and `captures/` files (byte-exact
  by rule). It runs the tool's check mode on them and refuses with the list of
  files the tool would change. A range that changes no Markdown runs nothing.
  Its tests start with a range that renames and edits a file left unformatted.
- **What the author runs.** `bazel run //tools:md_fill -- FILE...` writes the
  filled text; a branch that the gate refuses runs it and commits.
- **The build.** A `cc_binary` whose one new dependency is cmark-gfm (above,
  "The dependency"). How `merge_lane` gets
  the built binary (from the presubmit run that the premerge record already
  requires, or by its own `bazel run` from the main checkout) is Hopper's to
  settle before the tool's change.

**Per land.** `captures/gate.txt` (from `gate.sh`, `captures/gate-script.txt`)
times the check over the Markdown of the last two lands, F1223
(5e6e0f9b..74be4dfa) and F1222 (74be4dfa..9b926294), process start included,
under whatever load the machine had. It is reported and not deciding, by
[deciding measures](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/deciding-measures.md):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/gate.txt
5e6e0f9b..74be4dfa, 8 files: own prototype .082508685 s
5e6e0f9b..74be4dfa, 8 files: mdformat --check .656015795 s
74be4dfa..9b926294, 1 files: own prototype .056798593 s
74be4dfa..9b926294, 1 files: mdformat --check .433486380 s
cores 8
```

The prototype takes under 0.2 s per land; the C++ tool's time is not measured,
nor is Bazel's start if the gate needs a `bazel run`. Over the whole tree, for
scale (`captures/times.txt`, from `times.sh`, `captures/times-script.txt`):

```capture=docs/plan/notes/f1228-markdown-formatter/captures/times.txt
own prototype (writes) 2.986466075 s
dprint check 2.579456744 s
prettier --check 39.240088007 s
mdformat --check 71.407142831 s
cores 8
```

## The rollout

1. **The tool lands first**, with its tests, the gate in `merge_lane` switched
   off, and the rule text in
   [Markdown style](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/markdown-style.md): the formatter's
   output is the fill, never judged by eye; it refills only paragraphs, as
   cmark-gfm finds them, keeps an alert marker alone on its line, and leaves
   as written a paragraph with inline HTML or a hard break, and one it names
   because no line break fits.
2. **The first run lands at a quiet moment**: Main picks a time with few open
   branches, and the run is one commit of its own, with the `style:` prefix
   ([reformat commits](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/reformat-commit.md)), the 729 files
   filled and the 13 generated pages regenerated, reviewed by a render check
   that rendered HTML is unchanged in every file, sources and generated pages,
   and by a code check that every indented and fenced code block is unchanged
   byte for byte, as `render_check.py` checked here, and by an alert check
   that every block quote whose first line is an alert marker alone
   (`> [!NOTE]`) still has it alone, which the render check, knowing no
   alerts, cannot see. The next land, before
   any other, names that commit in `.git-blame-ignore-revs` (read by
   `git blame --ignore-revs-file`) and switches the gate on.
3. **Every open branch reruns the tool on its side.** Main tells every
   foreman, through its inbox, before the first run lands, to rebase each
   open branch in three steps (or a script that does the same):
   1. onto the style commit's parent, as any rebase;
   2. onto the style commit, taking the side of the commit being replayed
      (`--theirs` during a rebase) for each conflicting Markdown file, then
      running `bazel run //tools:md_fill` over the Markdown files the branch
      changes, never over a generated page or a file under `captures/`
      (`md_fill` refuses both), then regenerating the generated
      pages with `bazel run //tools:rules_gen -- --write`, committed;
   3. onto current main, as any rebase.

   Taking the replayed commit's side is safe only in step 2, where the style
   commit is the one change between the two sides; in a rebase straight onto
   a later main it would drop other lands' edits to the same file. The gate
   refuses a branch that skipped the rerun, so none lands unformatted.

## What russ decides

Nothing more: russ chose a formatter required to land, and Main chose our own
tool, which conflicts with no rule. Using mdformat instead would need an
exception to [freeze Python](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/freeze-python.md), which only
russ can give, and fences with languages for the tree's 25 indented code
blocks first.
