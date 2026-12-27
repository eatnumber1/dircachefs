# Checklist for the reviewer

Run this before you report, with the diff and the step text in front of you. A
no is a finding, cited and given its fix like any other; a yes you did not check
is a "suspect", not a "verified". The rules live where the links go; the
indexes list the rest.

1. Does the first commit of the slice hold only tests and the evidence that
   test first allows, and does the quoted run show those tests failing on
   the unchanged code, with no test weakened?
   [test first](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/test-first.md)
2. Is the diff free of any timer, sleep or retry loop?
   [no timers](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/no-timers.md),
   [no retry loops](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/no-retry-loops.md)
3. Does the diff keep to the rule against statistical methods on what can be
   known?
   [no statistics on the
   knowable](/docs/rules/style/no-statistics-on-the-knowable.md)
4. Did the author read the docs of each new tool, flag, API or library, and
   cite them where used?
   [read the docs](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/agents/read-the-docs.md)
5. Does each comment say the non-obvious why and name its source, with no
   plan-step number and no docstring that echoes the name?
   [comments name their source](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/comments-name-source.md),
   [no echo docstrings](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/no-echo-docstrings.md),
   [no step
   numbers](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/no-step-numbers-in-comments.md)
6. Is the backing's behaviour known for each operation the diff touches, does
   each branch it adds have a named input that reaches it, are the code, rows
   and agent-read text that nothing uses any more deleted, and does a design
   or model rely on nothing the target architecture removes?
   [behave like the backing](/docs/rules/design/behave-like-backing.md),
   [reachable cause](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/reachable-cause.md),
   [design from the intent](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/design-from-intent.md)
7. Does one way to do each thing remain, does every bound or limit cite its
   source, and does the change add no file that every future change of some
   kind must edit, and turn none into one?
   [one way](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/one-way-to-do-each-thing.md),
   [numbers cite their
   source](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/numbers-cite-their-source.md),
   [no conflict files](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/no-conflict-files.md)
8. Does the change copy a limit another component owns, or add a branch
   where an existing path would do?
   [reuse existing paths](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/design/reuse-existing-paths.md)
9. Did you run the reviewer checklist of `docs/abseil-utilities.md` section 3?
   [reach for Abseil](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/reach-for-abseil.md)
10. Do the tests fail without the fix, cover the failure paths, give the same
    verdict under any host load, and keep the coverage baseline?
    [load-agnostic tests](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/load-agnostic-tests.md),
    [never lower coverage](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/never-lower-coverage.md)
11. Do the commit subjects, bodies and trailers follow the rules, and is the
    trailer the model that wrote the commit?
    [commit subject](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/commit-subject.md),
    [commit body](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/commit-body.md),
    [trailer](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/coauthor-trailer.md)
12. Does your report separate what you verified from what you suspect, give
    each finding a file:line, the rule broken, the wrong behaviour or the
    blocking comment and the fix, keep
    every broken rule out of the remarks, and end with the findings block?
    [report only what you
    observed](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/report-only-observed.md)
13. Does each test exercise a production path, in the cheapest environment that
    shows its property: host-static, a guest, or host acceptance?
    [cheapest environment](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/cheapest-environment.md)

Guidance, not questions: before you rule a binary choice, check whether either
option is needed for the property at all
([binary choice](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/binary-choice-needed.md)). At design
review, ask whether this is the simplest design that proves the property
([simplest design](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/simplest-design-proves-property.md)).
