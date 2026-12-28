# Rules to turn into checks, 2026-12-22

Written by: Claude Opus 5.5 (Dircachefs Mechanization). russ, 2026-12-22:
"Please make a todo list of rules you should turn into checks." The reason is
his too: "We can have an unlimited number of mechanical checks, since those
only activate when they're violated. Agents have limited context though".

The list is the 216 rule files the inventory of 2026-12-10
(`rule-mechanization/inventory.tsv`) called `checkable` or `partial` that
still exist and still say `mechanized: none`: 100 of ours and 116 imported
Google ones (one of ours, "borrowed files in full", was deleted the same day).
Its fourth column has the check proposed for each. The inventory
is a lead, not a fact: 31 of the 42 rules it called fully checked were not, so
each rule is read before its check is built, and a few here may be done
already. A star marks a check the inventory expects to give some false alarms:
it is measured on the tree first, and dropped if they are many.

The order is by what a batch saves an agent from reading, for the work it
takes. When a check lands, its rule becomes one line, or keeps what the check
does not cover.

## What became of the batches (checked 2026-12-28)

By the `mechanized` line of each rule file, here and in groundrules, where the
shared rules went on 2026-12-27; the line can lag behind a check (row F199):

| Batch | Rules with a check |
|---|---|
| 1, settings | 5 of 10 |
| 2, matchers | 12 of 48 |
| 3, scans | 1 of 33 |
| 4, tests of dcfs, and guards | 0 of 18 |
| 5, buildifier | 0 of 3 |
| 6, Python linters | 0 of 50 |
| 7, shellcheck and shfmt | 0 of 36 |

Batches 6 and 7 are dropped (russ, 2026-12-28: "drop this"), since both
languages are being ported to C++. buildifier was started that day.

## First: which hash table (F4032)

russ, 2026-12-22, on a check for tables whose elements need stable addresses:
"follow Abseil's rule, not what I said." The rule is [Abseil's container
guide](https://abseil.io/docs/cpp/guides/container), which [Tip
136](https://abseil.io/tips/136) names as the reference: `flat_hash_map` "most
of the time"; `flat_hash_map<K, std::unique_ptr<V>>` when the values must stay
put but not the keys; `node_hash_map` when both must, which it calls rare. So
the check refuses an address into a table that moves its elements when it is
kept: stored in a member, or put in a member container. Returning one is
allowed, since a lookup's caller uses it at once. Its message gives those
three cases. A stale use it does not see may still crash a test: in
AddressSanitizer builds Abseil moves small hash tables on insertion.

## 1. Settings of tools we already run (10)

Turn on a clang-tidy check, a naming option, a compiler warning or a Bazel
feature, with today's sites on the shrinking list.

`style/do-thing-handle-return`*, `style/enum-class`,
`style/include-what-you-use`, `style/pointer-nullability`,
`google/cpp-concept-names`, `google/cpp-nonstandard-extensions`*,
`google/cpp-self-contained-headers`,
`google/cpp-static-and-global-variables`*,
`google/cpp-template-parameter-names`, `google/cpp-write-short-functions`*.

## 2. New clang-query matchers (48)

One query file and two fixtures each, in `tools/style_matchers/`, with a fix
in `MATCHER_FIXES`.

`style/abseil-logging`, `style/absl-time`*, `style/adl-hooks-hidden-friends`*,
`style/composition-over-inheritance`*, `style/context-first`,
`style/first-review-rulings`, `style/flat-namespaces`, `style/googletest`,
`style/load-agnostic-tests`*, `style/nodiscard`, `style/no-function-pointers`,
`style/no-globals`, `style/no-paths-after-startup`*,
`style/optional-ref-arguments`, `style/ownership`*, `style/pidfds-over-pids`*,
`style/program-output`, `style/statusbuilder`,
`style/status-only-error-channel`, `style/std-optional-string-view`,
`style/suite-wide-test-state`, `style/syscall-helpers-not-in-syscalls`,
`style/syscall-wrappers`, `design/coroutine-ready-rules`*,
`design/design-names-are-bytes`*, `design/write-through-phases`*,
`google/cpp-access-control`*, `google/cpp-aliases`*, `google/cpp-casting`,
`google/cpp-copyable-movable-types`*, `google/cpp-coroutines`,
`google/cpp-ctad`*, `google/cpp-disallowed-stdlib`,
`google/cpp-floating-point-types`, `google/cpp-inheritance`,
`google/cpp-lambda-expressions`*, `google/cpp-namespaces`,
`google/cpp-nonmember-static-member-and-global-functions`*,
`google/cpp-ownership-and-smart-pointers`*,
`google/cpp-preincrement-and-predecrement`, `google/cpp-return-values`*,
`google/cpp-run-time-type-information-rtti`, `google/cpp-rvalue-references`*,
`google/cpp-streams`*, `google/cpp-structs-vs-classes`*,
`google/cpp-structs-vs-tuples`*, `google/cpp-thread-local`,
`google/cpp-trailing-return`*.

## 3. Scans of the tree and of commits (33)

In `tools/repo_shape.py` or a C++ checker.

`style/block-comments-argument-names`, `style/bounded-retry-contention`*,
`style/cite-by-symbol`*, `style/comments-length`, `style/commit-body`*,
`style/commit-subject`, `style/fakes-not-mocks`,
`style/kernel-citation-form`*, `style/kernel-headers-match-test-kernel`*,
`style/markdown-style`, `style/module-layout`*, `style/no-uapi-copies`,
`style/numbers-cite-their-source`*, `style/test-only-code-location`,
`style/third-party-by-bazel`, `style/third-party-unmodified`,
`style/tla-conventions`, `style/todo-topic`, `style/warnings-are-errors`,
`agents/cd-into-lane`*, `licenses/test-only-code`,
`process/coauthor-trailer`,
`process/dont-modify-linux`*, `process/keys-stay-on-this-machine`*,
`process/no-host-installs`*, `process/test-weakening`*,
`google/cpp-file-comments`*, `google/cpp-file-names`,
`google/cpp-floating-literals`*, `google/cpp-inclusive-language`*,
`google/cpp-modules`, `google/cpp-names-and-order-of-includes`,
`google/cpp-the-define-guard`.

## 4. Tests of dcfs, and guards (18)

These protect the product, so each is judged by itself, not as a batch.

`style/no-timers`, `style/no-txn-across-syscall`,
`style/readone-unique-lookups`, `style/timers-host-tools`,
`design/bounded-memory`, `design/design-cancellation`*,
`design/dirty-row-no-sooner`, `design/identity-match`,
`design/identity-model`, `design/knobless`*, `design/power-loss-recovery`,
`design/root-required`, `process/bazel-kvm`*, `process/fail-no-answer`,
`process/never-push`, `process/parallelism-and-budget`,
`process/quiet-output`, `process/stay-in-lane`*.

## 5. buildifier (3)

One pinned tool checks all of these.

`style/bazel-dependency-lists`, `style/bazel-style`,
`style/bazel-target-names`*.

## 6. Python linters (50)

A pinned pylint, and a formatter, check nearly all of these. Python is
frozen, so the gain is small.

`style/python-modules`, `style/python-reviewer-decisions`,
`style/python-style`*, `style/python-tests`,
`google/python-2-12-default-argument-values`,
`google/python-2-14-true-false-evaluations`,
`google/python-2-17-function-and-method-decorators`,
`google/python-2-19-power-features`*, `google/python-2-1-lint`*,
`google/python-2-21-type-annotated-code`*, `google/python-2-2-imports`*,
`google/python-2-3-packages`, `google/python-2-4-exceptions`*,
`google/python-2-7-comprehensions-generator-expressions`,
`google/python-2-8-default-iterators-and-operators`,
`google/python-2-9-generators`*, `google/python-3-10-1-logging`,
`google/python-3-10-strings`*,
`google/python-3-11-files-sockets-and-similar-stateful-resources`*,
`google/python-3-12-todo-comments`, `google/python-3-13-imports-formatting`,
`google/python-3-14-statements`, `google/python-3-16-1-names-to-avoid`*,
`google/python-3-16-2-naming-conventions`, `google/python-3-16-3-file-naming`,
`google/python-3-16-4-guidelines-derived-from-guido-s-recommendations`,
`google/python-3-16-naming`, `google/python-3-17-main`,
`google/python-3-19-11-string-types`,
`google/python-3-19-12-imports-for-typing`,
`google/python-3-19-13-conditional-imports`*,
`google/python-3-19-15-generics`*, `google/python-3-19-1-general-rules`*,
`google/python-3-19-2-line-breaking`*, `google/python-3-19-4-default-values`,
`google/python-3-19-5-nonetype`, `google/python-3-19-6-type-aliases`,
`google/python-3-19-8-typing-variables`, `google/python-3-1-semicolons`,
`google/python-3-3-parentheses`,
`google/python-3-4-1-trailing-commas-in-sequences-of-items`*,
`google/python-3-4-indentation`, `google/python-3-5-blank-lines`,
`google/python-3-6-whitespace`, `google/python-3-7-shebang-line`,
`google/python-3-8-1-docstrings`*, `google/python-3-8-2-modules`,
`google/python-3-8-3-functions-and-methods`*, `google/python-3-8-4-classes`*,
`google/python-3-8-5-block-and-inline-comments`.

## 7. shellcheck and shfmt (36)

Two pinned tools check nearly all of these. Shell only shrinks here, so the
gain is small.

`style/google-shell-applies`, `style/guest-script-line-protocol`,
`style/guest-scripts-busybox-sh`, `style/guest-script-shfmt-conversion`,
`style/guest-scripts-no-set-e`, `style/host-scripts-bash`,
`style/script-header-comment`, `google/shell-aliases`,
`google/shell-arithmetic`, `google/shell-arrays`*,
`google/shell-case-statement`*, `google/shell-command-substitution`,
`google/shell-control-flow`, `google/shell-eval`,
`google/shell-file-extensions`*, `google/shell-file-header`,
`google/shell-function-location`*, `google/shell-function-names`,
`google/shell-indentation`, `google/shell-main`, `google/shell-pipelines`*,
`google/shell-pipes-to-while`, `google/shell-quoting`*,
`google/shell-shellcheck`*,
`google/shell-shell-files-and-interpreter-invocation`,
`google/shell-source-filenames`, `google/shell-suid-sgid`,
`google/shell-test-and`, `google/shell-testing-strings`,
`google/shell-todo-comments`, `google/shell-use-local-variables`*,
`google/shell-variable-expansion`*, `google/shell-variable-names`*,
`google/shell-when-to-use-shell`, `google/shell-which-shell-to-use`,
`google/shell-wildcard-expansion-of-filenames`.

## Not planned (17)

The inventory found no check for what is left of these, or only judgement.

`style/backing-syscalls-only-in-backing`*, `style/branching-discouraged`,
`style/error-handling-one-page`, `style/function-names`*,
`style/module-bazel-pins`, `style/names-are-bytes`*,
`style/no-test-only-things`, `design/daemon-crash-safe`,
`design/no-backcompat`, `design/no-bounded-delay`, `design/sync-points`,
`google/cpp-default-arguments`, `google/cpp-integer-types`,
`google/cpp-local-variables`, `google/cpp-noexcept`,
`google/cpp-operator-overloading`, `google/cpp-use-of-const`.
