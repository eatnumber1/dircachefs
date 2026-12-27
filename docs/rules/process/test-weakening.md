---
id: rule-test-weakening
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
purpose: A weakened test still passes but protects less (russ, 2026-12-22: "yes, a weakened test still passes but protects less").
who: [everyone]
applies_when: You delete, loosen, narrow or skip a test, or change a value it expects.
waits_for: [F1247, F1254, F1323, F1603]
section: test-weakening
order: 10
layout: block
title: Test weakening
index: process
index_order: 800
index_text: The history check lists every deleted test case, every assertion statement that is gone from the function that had it and every expected value changed in a looser assertion (a change from one exact expectation to another is none; russ, 2026-12-18; "Fix the weakens trailer so it's only needed on weakening tests") in a diff and refuses the commit unless it carries a Weakens: trailer with a reason; the reviewer judges the reason; a real loosening of a dcfs test goes to russ, who is also asked where AGENTS.md says so. A test that stops running is refused by the presubmit unless a Weakens entry names its label and gives one of three reasons, each checked: moved to or subsumed by a test in the run set at TIP, subject deleted (a path at BASE and not at TIP, no part of the test), or russ's dated words.
---

- An author must not weaken a test for speed or a pass.
- When a commit weakens a test, the commit must carry a `Weakens` line.
- A reviewer must judge each `Weakens` line.
- A reviewer must judge each `Grows` line.
- An author must not judge the `Weakens` line of the author.
- An author must not judge the `Grows` line of the author.
- When russ judges a `Weakens` line, the `Weakens` line must quote russ.
- When a commit loosens a dcfs test, russ must judge the `Weakens` line.
- When a commit deletes an unsubsumed check of a surviving subject, russ must
  judge the `Weakens` line.
- When a commit deletes the last check of a kind, russ must judge the `Weakens`
  line.
- When a commit deletes product behaviour, russ must judge the `Weakens` line.
- When a commit removes a test from the presubmit, the `Weakens` line must
  name the replacement, the deleted subject or the ruling of russ.
- When a commit grows a shrink-only list, the commit must carry a `Grows` line.

<!-- background -->

**When a check is subsumed** (russ, 2026-12-20: "Adopt as written"). Deleting
a test or check, or narrowing it to fewer builds, needs no ruling from russ
when its `Weakens:` line names the check that subsumes it and shows one of:
the same verdict by construction (the remaining check runs the same code on
the same inputs at least as often in the presubmit); the same verdict by
measurement (every run on record agrees, and a deliberate break the removed
check catches is caught by the remaining one too); or its subject deleted in
the same range. A kind is a build, a file system, a kernel or a tool.

**A commit that deletes a test case, loses an assertion from a function
or changes an expected value in a looser assertion does not
merge without a `Weakens:` trailer whose reason its judge accepts.** The
judge is the reviewer, and russ for a real loosening of a dcfs test
("Who judges", below). The history check (F282, `docs/plan/followups/`)
lists every deleted test case, every assertion statement lost and every
expected value changed in a looser assertion in each commit of the slice and
refuses the commit unless it carries the trailer (russ, 2026-12-18: "Fix the
weakens trailer so it's only needed on weakening tests"). When in doubt a
change is a
finding. `tools/weakens.cc` reads each changed test file whole, before and
after the commit, and judges its assertion statements, not the lines of the
diff (F1595). A deleted file is read as the old side against nothing;
nothing is read of an added file (it has nothing to lose) or of a language
without a reader: shell and Starlark assertions (`[ "$x" = y ]`,
`grep -q`) are not statements and stay uncaught. The body of a literal
`#if 0` (to its `#else`, `#elif` or `#endif`) and a `/* ... */` comment
are read as removed text. The body of a `#define` is read as the
statements of a function named `#define NAME`. A macro whose body calls
anything (a name followed by a parenthesis, that is no assertion and no
`if`, `while`, `for`, `switch`, `return`, `sizeof`, `alignof` or
`decltype`, or a parameter of the macro itself, which is a declarator
or a call of an argument; the arguments of an assertion in the body are
not looked at, they are its statements) is also judged whole: any
change of its body, a literal included, is a finding, since what the
called function or macro wraps is not read. A macro whose body calls
nothing and holds no assertion (`#define kLimit 5`) is not judged;
nothing in this check judges a constant redefined.

Known limits, said plainly: a row moved from one loop's table to
another's in the same function is free (rows are keyed by function
only); a macro redefined weaker for the tests after it (`#undef` and a
new `#define` between two cases), or a use switched to a new, weaker
macro, is read as a new macro and is no finding; a case with no
statement of its own (`CheckAll();`) put under `#if 0` or under
`#ifdef NEVER_DEFINED` has nothing to lose and is no finding; and the
check that a moved case's destination is built by a test counts a
`manual` or an incompatible `_test` target as a test.

- **A statement.** In a C++ file (`.cc`, `.h`, `.c`, `.cpp`, `.hpp`) an
  `EXPECT_` or `ASSERT_` name followed by a parenthesis, through the
  semicolon outside every bracket, so a chained `.Times(1)` or
  `.WillOnce(...)` is part of it, a streamed message (`<<` outside every
  bracket) is not (it never changes a verdict); one nested in another (in
  a mock action) is part of the outer. In a Python file a call of a
  method named `assert` and a capital (`self.assertEqual(...)`;
  `with self.assertRaises(E):` is one, to its closing parenthesis) and a
  bare `assert` through the end of its logical line. A table row, a dict
  row or a quoted line of any other call is no statement.
- **Its text.** The statement's tokens with the layout gone (whitespace,
  line breaks, comments and backslash continuations; a literal is kept
  byte for byte), so a re-wrapped, re-indented or commented statement is
  the same statement. The text also holds what stands before the
  statement in its line since the last semicolon or brace (`if (y) `) and
  the opening lines of the blocks around it inside its function (an
  `if (...) {`, a lambda's, a Python `if x:`; an `else` or `elif` carries
  the conditions it negates), so a condition put around an assertion
  changes it, and so does moving it into or out of a block or
  lambda. The condition of each enclosing `#if`, `#ifdef` or `#ifndef` is
  part of it too, outermost first (`#elif` and `#else` carry the
  conditions of the branches before them, as `else` does), so a case or a
  statement put under `#ifdef NEVER_DEFINED`, `#if false` or
  `#ifndef __linux__` changes all its statements (the case is no deleted
  test: its statements are the findings). A `while` or `do` header is a
  block header like an `if`'s. A `for` header, braced or not, is a mark
  (`for`) in the text, whatever it says: a statement the loop is around
  on both sides is equal on both, so a loop newly around a statement, or
  no longer around it, changes it (it may never run). The loop is the
  same when it stands in the same place among the headers around the
  statement.
- **A loop's header and table.** Each `for` loop (C++ both forms, range
  for, Python) gives a statement of the function for its header, with
  the elements of the inline lists in its container left out (`{1, 2}`
  is `{}`; a tuple, and a list that is not a subscript, so the
  list of `["a"] + extra` too), the
  layout gone. A header that changes in anything else (the variable, the
  condition, `cases` to `more`, `i < n` to `i < 0`) loses that statement:
  one finding per loop, not per statement inside. A `for` over a table
  written in place (`{1, 2}`, `["a", "b"]`; not a named container) also
  gives each row a statement, so a row lost is a finding and a row gained
  is none. A loop with no assertion in it gives neither in a helper
  function, but in a test case (a gtest case or a Python `def test_`) it
  gives both, braced or not: it may call a function that asserts. A lost
  statement is shown beside a new one of its own kind (an assertion, a
  header, a row).
- **A function.** A test case is the function of its gtest name
  (`TEST`, `TEST_F`, `TEST_P`, `TYPED_TEST`, `TYPED_TEST_P`: `Suite.Case`)
  or of a Python `def test_`; any other function is keyed by its name,
  qualified by the classes around it (`Fixture::SetUp`; a namespace gives
  nothing, and two overloads are one function). The function is the
  outermost one, so a lambda, a local class or a nested Python `def`
  belongs to it. A statement outside every function is the file's
  (`<file>`).
- **The difference.** For each function, the statements of the old
  file's function that the new file's lacks (with multiplicity: removing
  one of two equal ones counts), and those of the new that the old lacks.
  A statement moved within its function, however far, is in neither; moved
  to another function it is lost from the first. A function gone from its
  file and added, with the same key, to another file of the same commit
  has its lost statements paired against the copy's (identical text is
  free, else the rules below), when that file is built by a test: its name
  is in the `srcs` of a call of a macro ending `_test` in the BUILD.bazel
  of its package at the slice's tip. Otherwise it is gone, as before.
  Row F1603's graph check replaces that text check.
- **Pairing.** Each lost statement pairs with one new statement of the same
  function (the first that is free of it, once), else it is a finding. Free
  of each other means the same after these steps, and nothing else:
  `ASSERT_X` is `EXPECT_X`; `EXPECT_THAT(a, Eq(b))` is `EXPECT_EQ(a, b)`;
  `EXPECT_THAT(a, StrEq(b))` is `EXPECT_STREQ(a, b)`;
  `EXPECT_THAT(x, IsOk())` is `EXPECT_TRUE(x.ok())` (which swaps with
  `EXPECT_FALSE`) when `x` is names joined by `.`, `->` and `::` with call
  and subscript brackets;
  then the kind and the literal below. A bare Python `assert L == R[, M]`
  with `==` the only comparison and no `and`, `or`, `not`, `if`, `in` or
  `is` at its top level is free when the side that differs is only
  literals and the rest (the other side, the message) is the same; any
  other bare assert that changes is a finding.
- **The kind.** The macro or method is `EXPECT_` or `ASSERT_` `EQ` or
  `STREQ`, or one of the Python `assertEqual`, `assertListEqual`,
  `assertDictEqual`, `assertSequenceEqual`, `assertTupleEqual`; it is the
  same on both sides or moves within `{EQ, STREQ}` or within those five.
  No other kind qualifies for this step: not `THAT` (whatever its matchers),
  `STRCASEEQ`, `NE`, `LE`, `assertIn`, `assertCountEqual` or any other; a
  bare `assert` has the rule just above.
- **The literal.** The text outside the macro's arguments is the same on
  both sides, and every top-level argument that differs (split on the
  commas that are in no bracket and no literal) is only literals: one
  number (a minus sign allowed) or one or several adjacent string or char
  literals, a raw or triple-quoted one across lines included. A literal
  inside a call or an operator expression is a finding (`f("x")`,
  `offset % 4096`, `std::min(a, 100)`), and so is a differing argument of a
  call the statement leaves open.
- **As strict.** A lost statement that no new one is free of pairs with the
  first left one that checks as much (`tools/weakens_strict.cc`). The text
  around the two calls and the subject are the same, and what is wanted now is
  one of: another exact value (a literal, the name of a constant, or a list,
  tuple, dict, braced value or `StrCat` of the same shape, which may gain
  elements and loses none; a literal, an errno or a constant of the language
  does not become the name of another constant, which may be the product's own),
  bare, in `Eq`, or in an `ElementsAre`, `Pair`, `IsOkAndHolds`, `StatusIs` and
  their like, which hold when each part does; a longer text that has the old
  one in it, for `HasSubstr`, `StartsWith` and `EndsWith`; an exact text that
  has it; `IsOkAndHolds` for `IsOk`; one exact value for "not" another; and an
  `AllOf` with a part that is as strict. Any other matcher (`Contains`,
  `AnyOf`, `Not`) is as strict only as itself, and so is any other expression
  (a variable, a call), so a renamed function stays a finding: the text does
  not say that the two do the same.
- **A swap.** `TRUE` and `FALSE` (`assertTrue` and `assertFalse`), the rest
  of the text identical whatever its argument, is free; with a changed
  literal it is a finding.
- **The finding.** A lost statement is reported as a changed expected
  value, both statements printed, when an unpaired new statement is left
  in its function (the first, once), else as a removed assertion in the
  function; removed assertions of one function with the same lines are
  one finding, "(N times)". A test case that is gone from the new file
  (a deleted file included) is its deleted-test finding, once, whatever
  it asserted, and its statements are not judged, when that finding was
  made (a Python class renamed keeps the identity `test_x`, so none is,
  and the statements are lost); any other function that is gone loses
  its statements one by one, a deleted helper file's too.
- **The text of a line.** A comment is `//` in `.cc`, `.h`, `.c`, `.cpp`
  and `.hpp` files and `#` in any other, so Python's `//` is no comment. A
  `'` is a digit separator only after a number token (`1'000`), never after
  a name such as `u8`.
- **A grown input.** A `cmdline` of a BUILD target (also split over
  adjacent literals and lines) whose value is only literals joined by `+`
  is free when it differs from the old one only in values of keys listed in
  `tools/weakens_input_keys.txt`, each changed in its direction: `grows` (a
  non-negative integer, with no leading zero and at most 2147483647, that
  becomes a larger one) or `gains` (a comma-separated list of names of
  letters, digits and `_ - . :`, none empty, that keeps every element and
  adds some). The words keep their order. A key not
  in the table, a value changed the other way, a word added, dropped or
  renamed, a key twice and a value built with `%` or a variable are
  findings as before. A cmdline written on one line is not read by this
  check (the text check judges only a quoted line of its own, as the
  second literal of a split cmdline; row F1603 will read it as the test's
  args). The table is turned into a C++ array when the tool is built, and
  a line that does not fit `key | direction | why`, an unknown direction
  or a key twice fails that build, so the presubmit judges a range with
  its base's table. A line of it claims that a change in its direction
  cannot make the test check less (a larger workload under the same
  checks, or more cases beside the same ones); adding a line is a
  judgement the one review reads, not a shrink-only list (russ,
  2026-12-19: "Please tell Mechanization so it can fix the false-positive
  weakening check").

**What stays of the line pairing.** In a C++ or Python test file the
statements are the only judge of a line that names an assertion as code
(`EXPECT_`, `ASSERT_`, an assert method; a name inside a literal or a
comment does not count), and of every line inside a statement of the old
file; a removed comment that names one is no finding. Of the lines left (a
table row or an expected-output line that quotes an assertion included) a
removed line still pairs with an added line that normalizes alike (its
literals, numbers and names alike), and the pair is
a finding unless it changes only a literal argument of an exact kind (the
kind and the literal above); a line of only string literals is always a
finding when paired and changed, since only a statement can free it. A
removed line that pairs with nothing is no finding. A docstring (a statement
of a Python or Starlark file that is one string) is no such line when it is
removed. All lines pair this way
in a file whose language has no reader, a BUILD file and a file whose
contents are absent; the expectation files are judged by their own rules
(`tools/weakens_build.cc` and `tools/weakens_lists.cc`).

**Who judges.** The reviewer of the change judges its `Weakens:` and `Grows:`
reasons, never the author (russ, 2026-12-26, chose "Reviewer, plus your quoted
words": "The reviewer judges them. A weaker dcfs test needs your dated words
in the commit, but nothing on GitHub stops a wrong quote."; until then it was
Integration, called Main before). Where russ judges, the line quotes the
answer and its date, `russ YYYY-MM-DD: "WORDS"`, and the reviewer checks the
quote against where russ said it. A real loosening of a dcfs test goes to
russ (russ, 2026-11-27: "In the future, test weakening must go to you,
and _may_ go to me subject to your judgement, *except* for dcfs tests
which must go to me."). A change that checks as much as before does not (russ,
2026-12-18, to Main, on F1583, a dcfs test whose expectation went from one
exact value to another: "If it is not a loosening it does not need me"). Nor
does one that demands what the backing guarantees, even where the old test
forbade it (russ, 2026-12-27, on a test of an interrupted listing: "If it turns
out that the backing guarantees one page of results, then changing this test is
a _strengthening_, not a weakening"): the line names the guarantee, and the
reviewer checks it. russ is also asked in the cases the rule names.
A dcfs test is any test that checks dcfs's behaviour, wherever it lives, the
guest tests and the models of dcfs's own protocol among them, not the
tooling's.

The check is `//tools:weakens_tool`, which the presubmit
(`//tools:presubmit`) runs over the range.

**A test that stops running.** The presubmit's run-set stage (`RunSetStage`,
`tools/presubmit_main.cc`, row F1603) lists the tests its AFTER would run
at BASE and at TIP, and refuses a range in which a test listed at BASE is not
listed at TIP: deleted, renamed, made incompatible, tagged `manual` (a night
only run is no run) or filtered out. A `Weakens:` entry of a commit of the
range waives it only when it names its label and gives ONE of three
reasons, each checked by the presubmit:

- `Weakens: //a:t: moved to //x:t[, WHY]` or `subsumed by //x:t[, WHY]`:
  `//x:t` is in TIP's run set, not merely in the tree;
- `Weakens: //a:t: subject deleted: PATH[, WHY]`: `PATH` exists at BASE and
  not at TIP, and is no part of the test: no test file (`IsTestFile`,
  `tools/weakens.cc`) and none of the files the lost test names as its own at
  BASE (its srcs, guest script, data), which the presubmit reads by a query at
  BASE. Deleting the test's own source is no subject: "that is the test, not
  what it tests";
- `Weakens: //a:t: russ YYYY-MM-DD: "his words"`: a real date, not after the
  commit's own, and words that are not empty. russ is asked first.

Several labels with one reason are one entry: the labels one to a
continuation line, each but the last ended by a comma, the reason once at the
end after the last label's colon:

```text
Weakens: //a:t,
  //b:u,
  //c:v: subsumed by //x:t, the same cases
```

Any other line (prose, a night-only reason, a line on a single case or file)
waives no test; the refusal names the test, says why a line that names it
does not hold, and says the three forms. What the presubmit cannot know (that
`//x:t` covers the same, that a quote is russ's) is the reviewer's judgement.

- Only test files count (`IsTestFile`, `tools/weakens.cc`): test sources
  (`*_test.{cc,py,sh,bzl}`), BUILD files, and files under `test/`,
  `testdata/` and `testonly/`, among others.
- A deleted test case is a removed line declaring a gtest `TEST`, `TEST_F`,
  `TEST_P` or `TYPED_TEST`, a Python `def test_`, a shell test function, or
  a Starlark test macro call in a BUILD file, not re-added with the same
  name anywhere in the same commit.
- An entry lost from a list that tests are made from is a finding too
  (`tools/weakens_rosters.h`): a list, tuple or dict that a comprehension
  around a test rule goes over, or a loop of a macro that calls one, written
  there or as a constant, in the same file or loaded; and a constant that is
  the `srcs`, `data` or `tests` of a test. Free are an entry that moves to
  another such list in the same commit; one that only gets another name, if its
  other words stay and no other entry has them; and the name of a deleted file
  that has test cases, since those are judged. Not read are the condition of a
  comprehension (`if x not in SKIPPED`), the number of a `range`, a loop that
  calls `fail` and no test rule, a list given to a macro by position, a constant
  that reaches the test through a second .bzl file, and another attribute of a
  test, such as its `args`.
- The checks of a proof by crux (`Check(...)` and the like, in `bedrock/proof/`,
  `tools/kernel_proof/`, `tools/parser_proof/` and `tools/sqlite_proof/`) are
  judged like the macros of gtest. A proof also gets weaker by one more
  assumption, which is not read.
- A lost assertion or a changed expected value is a statement of a C++ or
  Python test file judged as above, or a line outside every statement (a
  table row, an expected-output literal) paired as in "What stays of the
  line pairing", when it is not free.

Exit 0: no findings, or every finding is waived by a reason. A commit's own
`Weakens: REASON` trailer covers the findings of that commit. A reason on
another commit of the range covers a finding only where it names its file
(the path, or the base name when no `/` stands before it and no other file of
the tree at the range's last commit has that base name, so `BUILD.bazel` names
none) or its test (the whole `Suite.Case` or `Class::Function`, or a target
name of more than one word that is no macro's name; the case or the function
alone, `Works` or `Write`, and a macro's name, `qemu_cc_test`, are ordinary
words), each as a whole word: the presubmit judges the range
as one (russ, 2026-12-12: "A full stack should be tests-first, not each
commit"), so a reason may sit on any commit of it, but it has to say what it
is about. `Weakens: none` followed by nothing, or by punctuation or a dash
only (`none.`, `none;`, `none -`, in any case), is a claim that nothing is
weakened, not a reason: harmless when the commit has no finding, a refusal
when it has one. A line that still ends in the `WHY` or `REASON` it was
copied with is no reason either. `Weakens: none: WHY` and `Weakens: none; WHY`,
with a reason in place of WHY, are the form for a finding that is no
weakening. The report names each finding and what waived it: its own
commit's reason, or the other commit's reason that names the file or the
test. A deleted test target of a BUILD file shows its label,
`//PACKAGE:NAME`, and a reason that names the label names the test: the
presubmit's run-set stage asks for each test that ran at BASE and not at TIP by
its label in a `Weakens:` line (tools/test_label.h is the one matching code). A
reason that waives such a target without naming its label is warned about (the
presubmit will ask for the label), and refused at once when the rule is a native
test rule (`cc_test`, `py_test`, `sh_test`, `java_test`) written at the top of
its file with a literal name and still gone at the range's last commit; a macro
(`qemu_cc_test`) may add suffixes or build its names in a comprehension, so
what the presubmit will ask for is not known at commit time. A native test
tagged `manual` has to be named too, though the presubmit, which never ran it,
would not ask. Exit 3: the report
names each finding (commit, file, line,
old and new text) without a waiver, and prints for each uncovered file the
line to add, `Weakens: FILE TEST: WHY`, with the file and the test filled in;
the author answers the judge's question
(the reviewer's, or russ's under "Who judges") and puts the reason in that
commit's message. Once the change's review has started, that is the
reword a history check demands, not an amend of the commit's tree,
and a weakening the judge rejects is undone in a new commit on top; before
review starts, the author may amend the commit or drop the weakening from
it. Any other exit is no verdict.

The trailer is the author's, one per commit, a line of the commit body's
final paragraph, beside the `Co-Authored-By:` line, the only paragraph the
check reads (`tools/weakens.cc`): `Weakens: REASON`. The reason names the
file or the test it is about when it sits on another commit than the one it
covers (above). The reason says what
is being judged and why the weakening is right (the test was wrong, the
behavior it pinned was a bug, the case is covered elsewhere); the judge
reads it, and a reason the judge rejects is a finding the
author fixes. The check cannot tell a true reason from an invented one,
as no trailer can.

Changing a hang guard is not a weakening (russ, 2026-12-11: "A hang guard
is not a weakened test since a timeout does not test correctness.").

**Lists that only shrink** (the grows check, `tools/grows.cc`, run by the
presubmit beside this one). About thirty lists of the tree are ratchets
(`tools/style_checks_allow.txt`, the `tools/repo_shape_*.txt` lists, ...): a
test checks each against the tree, so the list says what violations exist,
and a commit that adds a row to one admits a new violation. A commit that
grows a ratchet carries a `Grows: PATH REASON` line in its final paragraph,
once for each list it grows, 72 columns at most. A line for a list the
commit does not grow is refused, as is one with no reason.

A list declares itself with a header line `# shrink-only: FORMAT`, with
`prefix=TEXT` when only the rows that start with it shrink and
`approval=russ` when a growth needs his word. A list whose header says it
shrinks, only shrinks, does not grow or never grows and has no such line is
refused when a commit touches it (`# shrink-only: no` says the words mean
something else); a list a rule file names as a ratchet carries the marker
whatever its header says (F1559 asks for a tree-wide check of that). The
formats say what a row is, and growth is a group's weight above its weight
before the commit:

- `lines`: the line is the row. A new line is growth.
- `word`: the first word is the row; the reason after it may change.
- `count`: `PATH COUNT [| reason]`. A new path or a higher count is growth.
- `bar-count`: `PATH|FUNCTION|CHECK|COUNT`. The counts of a path and check
  are summed over the functions, so a function renamed, or a site fixed
  while another of the same file and check is added, is no growth; a new
  path or check, or a higher sum, is.
- `bars:N`: the first N `|`-separated fields are the row; the rest is a
  reason that may change. Growth is more rows for the first field.

A file the commit renames (`git diff-tree -M`) keeps its rows, so a rename
is no growth. A comment, a blank line, a reordering, a reason reworded, a
row removed or a count lowered is none. A new list with rows is growth. So
is a change of the list's own marker (its format, key fields, prefix or
approval), taking the marker away, deleting the list and moving it out of
`.txt`: each is judged by the marker the list had before the commit, so a
list that asked for approval=russ is not loosened without it.

A list whose marker says `approval=russ` takes only the trailer
`Grows: PATH russ YYYY-MM-DD Fnnnn`: the date of his ruling and the
followups row (`docs/plan/followups/Fnnnn.tsv`) that holds his verbatim
words, in quotes, right after `russ, YYYY-MM-DD` in one field of the row.
The check reads the row at the range's BASE, the tree main has before the
range, so the approval is already on main and cannot arrive in the change it
waives; it refuses a row that is missing there or has no such quote. Whether
the words are russ's and allow the growth is the reviewer's judgment, against
the row and its source, as the reviewer judges a `Weakens:` reason. The lists
that ask for it are the ones whose marker says so.

The presubmit judges each commit with the tool it built at BASE, so the check
bites for a range whose BASE has it.

Why: russ asked for the check on 2026-10-29 ("yes") and agreed to reopen it
on 2026-11-04 ("Yes, I agree") when the 2026-10-30 process cut of the
history checks was revisited.
