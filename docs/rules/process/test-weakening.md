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
index_text: The history check lists every deleted test case, every assertion statement that is gone from the function that had it and every expected value changed in a looser assertion (a change from one exact expectation to another is none; russ, 2026-12-18; "Fix the weakens trailer so it's only needed on weakening tests") in a diff and refuses the commit unless it carries a Weakens: trailer with a reason; Main judges every reason except one for a dcfs test, which russ judges, and may send any to russ; a weakening a later commit of the change undoes goes to no judge (russ, 2026-10-29: "yes"; reopened 2026-11-04: "Yes, I agree"; russ, 2026-11-27: "In the future, test weakening must go to you, and _may_ go to me subject to your judgement, *except* for dcfs tests which must go to me."; the clause on a weakening a later commit undoes is Church's reading, 2026-11-27).
---

**A commit that deletes a test case, loses an assertion from a function
or changes an expected value in a looser assertion does not
merge without a `Weakens:` trailer whose reason its judge accepts, unless a
later commit of the change undoes it** (that exception is Church's
reading, 2026-11-27; until row F1254 lands, a weakening commit that a
check refuses for want of a trailer or a record gets an `undone by`
trailer, below). The judge is Main, except for a dcfs test, whose judge is
russ. The history check (F282, `docs/plan/followups/`) lists every deleted
test case, every assertion statement lost and every expected value changed
in a looser assertion in each commit of the slice and refuses the commit
unless it carries the trailer (russ, 2026-12-18: "Fix the weakens trailer
so it's only needed on weakening tests"). When in doubt a change is a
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
  No other kind qualifies: not `THAT` (whatever its matchers), `STRCASEEQ`,
  `NE`, `LE`, `assertIn`, `assertCountEqual` or any other; a bare `assert`
  has the rule just above.
- **The literal.** The text outside the macro's arguments is the same on
  both sides, and every top-level argument that differs (split on the
  commas that are in no bracket and no literal) is only literals: one
  number (a minus sign allowed) or one or several adjacent string or char
  literals, a raw or triple-quoted one across lines included. A literal
  inside a call, an operator expression, braces or brackets is a finding
  (`f("x")`, `offset % 4096`, `std::min(a, 100)`, `{1, 2}`), and so is a
  differing argument of a call the statement leaves open.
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
  or a key twice fails that build, so the history gate judges a range with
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
removed line that pairs with nothing is no finding. All lines pair this way
in a file whose language has no reader, a BUILD file and a file whose
contents are absent; the expectation files are judged by their own rules
(`tools/weakens_build.cc` and `tools/weakens_lists.cc`).

**Who judges** (russ, 2026-11-27, to Main: "In the future, test weakening
must go to you, and _may_ go to me subject to your judgement, *except* for
dcfs tests which must go to me."; row F1245):

- Main judges every `Weakens:` reason except one for a dcfs test; a
  weakening a later commit undoes goes to no judge (below; Church's
  reading, 2026-11-27).
- Main may send any reason to russ, by Main's own judgment.
- A weakening of a dcfs test goes to russ, and russ judges it, except one
  a later commit undoes (below; Church's reading, 2026-11-27).

**What a dcfs test is.** russ chose "Tests of the filesystem" (russ,
2026-11-27, through Main; row F1245 records it), with the text: "Any test
that checks dcfs the filesystem's behaviour, wherever it lives: dcfs/, the
guest tests under test/qemu that exercise dcfs (write.sh, fault_power.sh,
the guest *_test.cc), and the formal models of dcfs's own protocol. Not
tooling tests (cost attribution, flight decoder) or the agent machinery's
models (admission), which I judge." ("I" is Main.) So a dcfs test is one
that mounts dcfs or runs its code and checks what dcfs does, or that models
or checks dcfs's own protocol, wherever it lives. That sentence and the
text after it up to "The record" (the member list, the helper paragraph in
it and the paragraph after the list) are Church's reading, not russ's words
(row F1245). A check applies that by path, with these members:

- every test file under `dcfs/`;
- every test under `test/qemu/guest/`, its expected-failure, golden and
  budget lists included (a budget pins what dcfs costs, so it is dcfs's
  behaviour), except these, which run benchmarks or measurements, or check
  the guest, the kernel, a backing file system or a helper of the harness,
  and check nothing of what dcfs does: `flight_*`, `bench*.sh`, `boot.sh`,
  `*_selftest.sh`, `ram_disks.sh`, `kernel_bug_repro.sh`,
  `casefold_tune_oops.sh`, `nfs_backing.sh`,
  `kernel_facts_test.cc`, `kernel_facts_btrfs_commit_test.cc` and
  `kernel_facts_btrfs_dio_test.cc` (the kernel's facts, pinned by
  [kernel facts in the gate](/docs/rules/style/kernel-facts-in-gate.md)),
  `sync_point_cost_test.cc` (an opt-in measurement of the backing file
  systems, on fresh formats with no dcfs mounted), `cpus_test.cc`,
  `tcg_boot_test.cc`, `scsi_disks_test.cc`, `pmu.sh`,
  `quiet_kernel.sh`, `noisy_kernel.sh`, and the tests of helpers
  (`guest_test.cc`, `golden_test.cc`, `sqlite_verdict_test.cc`,
  `sync_point_counts_test.cc`). These exceptions narrow russ's "the guest
  *_test.cc" to the ones that exercise dcfs.

  A helper under `test/qemu/guest/` (a file that is no test and no list: a
  library, a shared script, `init`) takes the class of the tests that use
  it, since a change to it can weaken them. It is a member unless it is
  named here as not one: `flight_*` (the flight recorder, which `init`
  starts and whose failure changes no verdict), and `ram_disks_lib.sh`,
  `kernel_mode_lib.sh`, `sqlite_verdict.cc`/`.h` (used only by its own
  test), `sync_point_counts.cc`/`.h` and `tracefs.cc`/`.h`, which no member
  uses.
  So `lib.sh`, `init`, `cost_lib.sh` (it measures what the member budgets
  check), `guest.cc`/`.h`, `golden.cc`/`.h`, `golden_expand.cc`,
  `ramdisk_lib.sh`, `strace_lib.sh` and every other helper are members. A
  commit that adds a helper no member uses adds it to that list. A test of a
  helper is excluded above even when the helper is a member: it checks the
  harness, and the dcfs tests that use the helper still check dcfs;
- every file under `third_party/pynfs/`, but its `README.md` and its
  `BUILD.bazel` and `.bzl` files (the BUILD bullet below). Step F1131's pynfs
  change, Saltzer's (branch `f1131-pynfs`) and not yet on `main`, adds
  that directory; row F1323 puts this bullet in the present tense when
  that change lands. The
  directory is to hold what decides the verdict of the guest test that runs
  the pinned pynfs suite against an NFS export of dcfs: the outcomes
  accepted as the same with and without dcfs, the list of tests it runs,
  the runner, and any local patch of the suite; so a weakening there
  weakens a dcfs test (Main's ruling of 2026-12-01, relayed by Saltzer, row
  F1317: third_party/pynfs "is a dcfs test suite and belongs in the
  test-weakening members"). The tests of
  the runner's own code are members too, unlike a test of a helper under
  `test/qemu/guest/`: they pin how the runner judges an outcome against
  the accepted ones, and loosening them weakens the suite as an edit of
  those outcomes does (Main, 2026-12-01, row F1317). That the rest of the
  directory counts, and `README.md`, `BUILD.bazel` and `.bzl` files do
  not, is Church's reading;
- every file under `formal/` (models, configurations, trace logs,
  `formal/known_bugs/`, `formal/limitations/`, `formal/coverage/`,
  `formal/trace_tests/`, `dcfs_modules_test.py`), but its `BUILD.bazel` and
  `.bzl` files (the next bullet), its `README*.md` and `tlc_measured.tsv`
  (TLC's run times), except a file whose name, with a leading `MC_`
  or `MC` dropped and compared without case or underscores, starts with
  `flightrecorder` (so `MC_flight_recorder.cfg` is excluded, and
  `MC_liveness.cfg`, `MC_lifetime.cfg` and `Trace.tla` are members), and
  the trees `formal/spec_check/`, `formal/testdata/`, `formal/testonly/` and
  `formal/trace_tests/testdata/`;
- in a `BUILD.bazel` or `.bzl` file under `test/qemu/`, `formal/` or
  `third_party/pynfs/`, a test target is a member when any one of its
  tests is a member test above: its guest script, the tests in its own
  `srcs`, its spec, configuration or trace log; and a test target with a
  label under `//third_party/pynfs` in its `srcs`, `data` or `deps` is a
  member, since that directory decides its verdict (row F1317). A
  `qemu_cc_test` with empty `srcs` is classified by the `srcs` of the
  `alwayslink` `cc_library` in its direct `deps` (`:setid_diff_lib_*` and
  `:removed_test_lib` hold members; `:kernel_facts_lib`,
  `:kernel_facts_btrfs_commit_lib`, `:kernel_facts_btrfs_dio_lib` and
  `:tcg_boot_lib` do not). Other
  than a label under `//third_party/pynfs`, a helper library in `deps`, a
  file in `data` (a golden or an expected list) and `dcfs = True` classify
  nothing, so `golden_test` and `guest_test`, whose tests are tests of
  helpers, are not members. The native runs (`xfstests_*_native_test_*`,
  `xfstests_native=1`) run no dcfs and are not members. Such a file is a
  member only through those targets.

Any other path is outside the members (the rest of `test/qemu/`: the
host-side harness, cost attribution, the flight decoder; and `tools/`), and
a check treats a test there as no dcfs test. A test outside these members
that checks dcfs's behaviour is still a dcfs test, and goes to russ; the
commit that adds it adds it to this list.

**The record** (Main's reading, 2026-11-27, not russ's words): the author
adds a `plan:` commit to the branch whose body holds, for each weakened test
file and reason (except a weakening a later commit undoes, below;
Church's reading, 2026-11-27), a line
`Weakens-judged:` standing alone, followed by lines indented by four
spaces: the file's path; `reason: ` and the `Weakens:` reason as the
trailer gives it; then the judge, the date and the judge's words, quoted,
which the author copies verbatim from the message that sends the judgment.
`//tools:commit_subjects` exempts lines indented by four spaces from
the body's 72 columns, so a long path, reason or quote needs no wrapping:

```text
Weakens-judged:
    test/qemu/guest/write.sh
    reason: REASON
    russ, 2026-11-27: "WORDS"
```

The path and the reason, not a commit hash, key the record, so a reword or
a rebase that keeps the reason leaves it true, and a later weakening of the
same file with its own `Weakens:` reason needs its own record. Only an
accepted reason is recorded: a rejected one is a finding the author fixes,
and the weakening does not merge. Main sends the judgment and does not
commit on lanes. Which judge a finding goes to, and that its record is
there, is not yet checked: row F1247.

The check is `//tools:weakens_tool`, which the history gate
(`//tools:history_gate`) runs over the range.

**A test that stops running.** The gate's run-set stage (`RunSetStage`,
`tools/history_gate_main.cc`, row F1603) lists the tests its AFTER would run
at BASE and at TIP, and refuses a range in which a test listed at BASE is not
listed at TIP (deleted, renamed, made incompatible, tagged or filtered out)
unless a `Weakens:` line of a commit of the range names its full label:
`Weakens: //pkg:name: what stopped running and what runs instead`. A test
that no longer runs is weakened as much as one that asserts less, and this
check is what holds it; the text check above does not see it.

- Only test files count (`IsTestFile`, `tools/weakens.cc`): test sources
  (`*_test.{cc,py,sh,bzl}`), BUILD files, and files under `test/`,
  `testdata/` and `testonly/`, among others.
- A deleted test case is a removed line declaring a gtest `TEST`, `TEST_F`,
  `TEST_P` or `TYPED_TEST`, a Python `def test_`, a shell test function, or
  a Starlark test macro call in a BUILD file, not re-added with the same
  name anywhere in the same commit.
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
words), each as a whole word: the gate judges the range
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
`//PACKAGE:NAME`, and a reason that names the label names the test: the gate's
run-set stage asks for each test that ran at BASE and not at TIP by its label
in a `Weakens:` line (tools/test_label.h is the one matching code). A reason
that waives such a target without naming its label is warned about (the gate
will ask for the label), and refused at once when the rule is a native test
rule (`cc_test`, `py_test`, `sh_test`, `java_test`) written at the top of its
file with a literal name and still gone at the range's last commit; a macro
(`qemu_cc_test`) may add suffixes or build its names in a comprehension, so
what the gate will ask for is not known at commit time. A native test tagged
`manual` has to be named too, though the gate, which never ran it, would not
ask. Exit 3: the report
names each finding (commit, file, line,
old and new text) without a waiver, and prints for each uncovered file the
line to add, `Weakens: FILE TEST: WHY`, with the file and the test filled in;
the author answers the judge's question
(Main's, or russ's under "Who judges") and puts the reason in that
commit's message. Once the change's review has started, that is the
reword a history check demands, not an amend of the commit's tree,
and a weakening the judge rejects is undone in a new commit on top; before
review starts, the author may amend the commit or drop the weakening from
it. If a later commit undoes the weakening, and the commit that weakened
carries no `Weakens:` trailer (which the weakens check refuses today) or,
once row F1247's check lands, one with no `Weakens-judged:` record (a
reason the judge rejected, or one not yet judged, which F1247's check
refuses), the refusing check still reads the weakening commit alone and
refuses the range until row F1254 of `docs/plan/followups/` lands. Until
then the author sets the trailer by the reword 3a allows to
`Weakens: undone by "SUBJECT"`, naming the undoing commit by its subject,
and the round's reviewer confirms, from the whole branch diff against
base, that the later commit undoes the weakening (once row F1247's check
lands, that check confirms it instead); since the weakening does not
land, it goes to no judge under "Who judges" and needs no
`Weakens-judged:` record; row F1247's check accepts, with no record, a
trailer that starts `undone by "` and whose quoted subject is the subject
of a later commit in the range, only when `//tools:weakens_tool` run over
the range's whole diff (base to HEAD as one patch) reports no finding in
the files that commit weakened. From "Once the change's review has
started" to here is Church's reading of reviewed slices 3a (2026-11-27),
not russ's words. Any other exit is no verdict.

The trailer is the author's, one per commit, a line of the commit body's
final paragraph, beside the `Co-Authored-By:` line, the only paragraph the
check reads (`tools/weakens.cc`): `Weakens: REASON`. The reason names the
file or the test it is about when it sits on another commit than the one it
covers (above). The reason says what
is being judged and why the weakening is right (the test was wrong, the
behavior it pinned was a bug, the case is covered elsewhere); the judge
under "Who judges" reads it, save a weakening a later commit undoes, which
goes to no judge (above), and a reason the judge rejects is a finding the
author fixes. The check cannot tell a true reason from an invented one,
as no trailer can.

Changing a hang guard is not a weakening (russ, 2026-12-11: "A hang guard
is not a weakened test since a timeout does not test correctness.").

**Lists that only shrink** (the grows check, `tools/grows.cc`, run by the
history gate beside this one). About thirty lists of the tree are ratchets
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
the words are his and allow the growth is Main's judgment, against the row
and its source, as Main judges a `Weakens:` reason. The lists that ask for it
are the ones whose marker says so.

The gate judges each commit with the tool it built at BASE, so the check
bites for a range whose BASE has it.

Why: russ asked for the check on 2026-10-29 ("yes") and agreed to reopen it
on 2026-11-04 ("Yes, I agree") when the 2026-10-30 process cut of the
history checks was revisited.
