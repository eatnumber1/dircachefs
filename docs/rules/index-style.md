# Index of style rules

The rules for writing or reviewing any code or document: naming, errors,
logging, comments, types, formatting, Bazel files, shell, Python, docs and
commit style. Each line is a ratified rule, in russ's words, or marked as an
orchestrator ruling, with the date where there is one and a link to the section
that holds its reasoning, except the group of conventions derived from the tree
at the end, which has no ratifying words. A task reads the generated guide of
its audience instead (below); `AGENTS.md` says which indexes to read for which
task.

Each rule is a file in `docs/rules/style/`, with its text and front matter.
These lines are kept by hand. Generated from the front matter are the
[authors' guide](/docs/rules/authors-guide.md) (every rule, by section), one
index per reviewer kind (`reviewer-*.md`, the rules no check enforces) and
[the table of checked rules](/docs/rules/mechanized.md); `docs/style.md` is
the whole guide on one page.

- Precedence: AGENTS.md, these indexes and the rules they link, then Google's
  guides, then Abseil's Tips of the Week as guidance (russ, 2026-10-09).
  [style](/docs/rules/style/precedence-abseil-tips.md),
  [style 1.2](/docs/rules/style/reach-for-abseil.md)
- Google's style rulings, when unambiguous and not overruled by our style
  guide, are law; judgement only where the guides are ambiguous (obvious
  cases you settle, otherwise ask russ) (russ, 2026-10-19).
  [style](/docs/rules/style/google-is-law.md)
- Format with the repository's `.clang-format`; clang-tidy and the clang-query
  matchers run on our code and their findings are errors.
  [style 1.1](/docs/rules/style/formatting-enforced.md),
  [style 1.1](/docs/rules/style/structural-style-checks.md)
- A mechanical reformat commit uses the `style:` prefix (orchestrator ruling,
  2026-10-18). [style 1.1](/docs/rules/style/reformat-commit.md)
- Include what you use, and no copies of UAPI definitions.
  [style 1.1](/docs/rules/style/include-what-you-use.md),
  [style 1.1](/docs/rules/style/no-uapi-copies.md),
  [style 1.1 (russ, 2026-10-18)](/docs/rules/style/kernel-headers-match-test-kernel.md)
  (its one exception: the `USER_NS_INIT_INO` `#ifndef` block, russ 2026-10-18)
- Prefer `consteval`, or `constexpr`, whenever feasible, so bugs are emitted
  at compile time instead of needing a test; overrides Google's "avoid
  complexifying function definitions" only where the design is not distorted
  (russ, 2026-10-19). [style 1.1](/docs/rules/style/prefer-consteval.md)
- Every bound, limit or size constant says where its value comes from: a
  kernel or man-page contract cited at its source, a measurement, or russ's
  ruling; "headroom" is not a source (russ, 2026-10-20: "Agreed").
  [style 1.1](/docs/rules/style/numbers-cite-their-source.md)
- Warnings are errors: `-Werror` today, `-Weverything -Werror` from phase 7.
  [style 1.1](/docs/rules/style/warnings-are-errors.md)
- Narrowing Google's C++ rules:
  [optional and string_view](/docs/rules/style/std-optional-string-view.md),
  [function names: CamelCase, except the `Syscalls` interface's members (lower-case man-page names, the thin layer in `RealSyscalls`); `Syscalls` is the only seam, owning types are RAII at creation (russ, 2026-10-19); lower-case accessors and `set_x` mutators (russ, 2026-10-19: "Google's style guide stands. Lowerecase getters and setters are permitted.")](/docs/rules/style/function-names.md),
  [macros are discouraged; a new one needs russ's approval
  (russ, 2026-10-19)](/docs/rules/style/macros-discouraged.md),
  [non-const locals (russ, 2026-10-11)](/docs/rules/style/locals-non-const.md),
  [flags only in main (russ, 2026-10-11)](/docs/rules/style/flags-in-main-only.md),
  [no function pointers (russ, 2026-10-11)](/docs/rules/style/no-function-pointers.md),
  [Abseil time types (russ, 2026-10-17)](/docs/rules/style/absl-time.md),
  [container algorithms (russ, 2026-10-10)](/docs/rules/style/absl-container-algorithms.md),
  [`absl::FixedArray`, not `std::vector`, for a buffer sized once (russ, 2026-10-10)](/docs/rules/style/fixed-arrays.md),
  [composition over inheritance (russ, 2026-10-18)](/docs/rules/style/composition-over-inheritance.md),
  [`[[nodiscard]]` (russ, 2026-10-10)](/docs/rules/style/nodiscard.md),
  [ownership: a descriptor is a `FileDescriptor`; a raw `int` only at the
  libc doors (russ, 2026-10-20)](/docs/rules/style/ownership.md),
  [module layout](/docs/rules/style/module-layout.md),
  [ASCII only](/docs/rules/style/ascii-only.md),
  [no exceptions](/docs/rules/style/no-exceptions.md),
  [`ReadOne`](/docs/rules/style/readone-unique-lookups.md).
- Namespaces are flat (russ, 2026-10-07) and `dcfs` names are not qualified
  inside `dcfs` (russ, 2026-10-10).
  [style 1.3](/docs/rules/style/flat-namespaces.md),
  [style 1.3](/docs/rules/style/unqualified-dcfs-names.md)
- A name says what distinguishes the thing and never repeats the namespace: no
  identifier in `dcfs/` begins with `Dcfs` (step 25.14).
  [style 1.3](/docs/rules/style/name-never-repeats-namespace.md)
- Express invariants in the type system, not in comments (russ, 2026-10-17:
  "It's easy to ignore a comment. The compiler enforces types.").
  [style 1.4](/docs/rules/style/types-over-comments.md),
  [style 1.4](/docs/rules/style/enum-class.md)
- Errors are `absl::Status`/`StatusOr` only, built with `StatusBuilder` and
  propagated with the short macros.
  [style 1.6](/docs/rules/style/error-handling-one-page.md),
  [style 1.6](/docs/rules/style/status-only-error-channel.md),
  [style 1.6](/docs/rules/style/statusbuilder.md),
  [style 1.6](/docs/rules/style/propagate-with-macros.md)
- A Status is never dropped from a message (russ, 2026-10-17: "*ALWAYS* include
  the Status"), and messages follow the accumulation rules.
  [style 1.6](/docs/rules/style/status-messages.md),
  [style 1.6](/docs/rules/style/status-never-dropped.md)
- A function that does several things is guards, then one straight line of
  effects; the signature says whether it can fail; program output is
  `absl::PrintF` (russ, 2026-10-10).
  [style 1.6a](/docs/rules/style/function-shape.md),
  [style 1.6a](/docs/rules/style/signature-says-can-fail.md),
  [style 1.6a](/docs/rules/style/program-output.md)
- Return a failed Status or log, never both; log levels (russ, 2026-10-08).
  [style 1.7](/docs/rules/style/status-or-log.md),
  [style 1.7](/docs/rules/style/logging-levels.md)
- Comments say the non-obvious why, never the obvious what.
  [style 1.9](/docs/rules/style/comments-self-explanatory.md),
  [style 1.9](/docs/rules/style/comments-invariants.md),
  [style 1.9](/docs/rules/style/no-echo-docstrings.md),
  [style 1.9](/docs/rules/style/comments-lower-layer.md),
  [style 1.9](/docs/rules/style/comments-name-source.md)
- Comment length (orchestrator ruling, 2026-10-18).
  [style 1.9](/docs/rules/style/comments-length.md)
- No plan-step number in a code comment (plan step 25.45 item 4,
  2026-10-18; the entry's words, not russ's).
  [style 1.9](/docs/rules/style/no-step-numbers-in-comments.md)
- No first person in the style guide and the reference docs (plan step 25.45
  item 4, 2026-10-18; the entry's words, not russ's).
  [style 7](/docs/rules/style/no-first-person-in-reference-docs.md)
- Sync-point terms (russ, 2026-10-18: "fsync _is_ a sync point, just not a
  syncfs point."). [style 1.9](/docs/rules/style/sync-point-terms.md)
- Bazel files follow buildifier's BUILD style; everything goes through Bazel;
  third-party code is fetched and pinned by Bazel.
  [style 3](/docs/rules/style/bazel-style.md),
  [style 3](/docs/rules/style/everything-through-bazel.md),
  [style 3](/docs/rules/style/third-party-by-bazel.md)
- No binary blobs in the repository without russ's permission (russ,
  2026-10-21: "no binary blobs in the repository without my permission");
  each is listed in `tools/approved_binaries.txt`.
  [style 3](/docs/rules/style/no-binary-blobs.md)
- Every file we wrote has an SPDX header (step 7.8) naming an allowed licence;
  a non-MIT one is listed in `tools/third_party_files.txt`.
  [licenses](/docs/licenses.md#rule-spdx-licenses)
- Unmodified third-party code we carry copies of is exempt from our rules; if
  we modify it, all of it matches our rules, with TDD (russ, 2026-10-19:
  "However, if we need to modify the code at all, it must all be changed to
  match our rules (including TDD testing!!!!).").
  [style 3](/docs/rules/style/carried-third-party.md)
- Minimize shell: new tools are C++ (russ, 2026-10-11/17); host scripts are bash
  and guest scripts busybox sh. [style 4](/docs/rules/style/cpp-over-shell.md),
  [style 4](/docs/rules/style/host-scripts-bash.md),
  [style 4](/docs/rules/style/guest-scripts-busybox-sh.md)
- Host tooling has a style and is reviewed (russ, 2026-10-17: "I want *some*
  style. I just don't care what it is."); Python follows Google's guide.
  [style 5](/docs/rules/style/host-tooling-has-style.md),
  [style 5](/docs/rules/style/python-style.md)
- Docs: decisions go in design.md, behavior in README.md, plan files belong to
  the orchestrator. [style 7](/docs/rules/style/where-things-go.md)
- Prose and Markdown follow the style guide.
  [style 7](/docs/rules/style/prose-style.md),
  [style 7](/docs/rules/style/markdown-style.md)
- Commit subjects start with the plan step; the body says why and ends with the
  Co-Authored-By trailer of the model that wrote the commit (russ, 2026-10-18).
  [style 7](/docs/rules/style/commit-subject.md),
  [style 7](/docs/rules/style/commit-body.md)
- No test-only things in production code (russ, 2026-10-09), and no test peers.
  [style 8](/docs/rules/style/no-test-only-things.md),
  [style 8](/docs/rules/style/no-test-peers.md)
- Narrowing Google's C++ rules, split out of larger rules: [Every pointer says
  whether it may be null](/docs/rules/style/pointer-nullability.md) (russ,
  2026-10-10), [No char * for
  strings](/docs/rules/style/no-char-pointer-strings.md) (russ, 2026-10-11),
  [Banned std names](/docs/rules/style/banned-std-names.md) (russ, 2026-10-10),
  [Optional read-only arguments](/docs/rules/style/optional-ref-arguments.md)
  (orchestrator ruling, 2026-10-18), [A POSIX macro comes from its C
  header](/docs/rules/style/posix-macro-includes.md) (orchestrator ruling,
  2026-10-18).
- Function shape, split out of larger rules: [Do the thing, handle the failure,
  go on](/docs/rules/style/do-thing-handle-return.md) (russ, 2026-10-10), [Write
  the failure message where it is
  found](/docs/rules/style/failure-message-where-found.md) (russ, 2026-10-11),
  [Blank lines separate a function's
  things](/docs/rules/style/blank-lines-separate-things.md) (russ, 2026-10-11),
  [Rulings from the first style
  review](/docs/rules/style/first-review-rulings.md) (orchestrator ruling,
  2026-10-10).
- Comments, split out of larger rules: [Comments explain the
  why](/docs/rules/style/comments-explain-why.md) (russ, 2026-10-12), [How to
  cite the kernel](/docs/rules/style/kernel-citation-form.md) (russ,
  2026-10-17).
- Shell, split out of larger rules: [Google's shell guide
  applies](/docs/rules/style/google-shell-applies.md) (russ, 2026-10-17), [Shell
  script length](/docs/rules/style/shell-script-length.md) (russ, 2026-10-07),
  [C++ over shell, two
  allowances](/docs/rules/style/cpp-over-shell-allowances.md) (russ,
  2026-10-17), [Converting a guest script to
  shfmt](/docs/rules/style/guest-script-shfmt-conversion.md) (orchestrator
  ruling, 2026-10-18).
- Python, split out of a larger rule: [Python tests inject the
  environment](/docs/rules/style/python-tests-inject-environment.md)
  (orchestrator ruling, 2026-10-16).
- Conventions derived from the tree, not ratified rules (the style guide's
  introduction calls them that): these texts had no marker, date or ruling
  before the split, so none is russ's ratified wording: [ADL hooks are hidden
  friends](/docs/rules/style/adl-hooks-hidden-friends.md), [Where test-only code
  goes](/docs/rules/style/test-only-code-location.md), [Integer
  types](/docs/rules/style/integer-types.md), [TODO names what it waits
  for](/docs/rules/style/todo-topic.md), [Include
  blocks](/docs/rules/style/include-blocks.md), [Undo is an
  absl::Cleanup](/docs/rules/style/undo-is-cleanup.md), [Comments are facts at
  the line](/docs/rules/style/comments-are-facts.md), [Prefer a Status consumed
  by its statement](/docs/rules/style/prefer-status-consumed.md), [Function
  shape: the checks](/docs/rules/style/function-shape-mechanized.md), [Abseil
  logging, nothing on top](/docs/rules/style/abseil-logging.md), [/* */ only for
  argument names](/docs/rules/style/block-comments-argument-names.md), [Bazel
  target names](/docs/rules/style/bazel-target-names.md), [Bazel
  comments](/docs/rules/style/bazel-comments.md), [Bazel dependency
  lists](/docs/rules/style/bazel-dependency-lists.md), [MODULE.bazel
  pins](/docs/rules/style/module-bazel-pins.md), [Guest scripts do not use set
  -e](/docs/rules/style/guest-scripts-no-set-e.md), [A script's header
  comment](/docs/rules/style/script-header-comment.md), [Python
  modules](/docs/rules/style/python-modules.md), [Python
  tests](/docs/rules/style/python-tests.md), [Python reviewer
  decisions](/docs/rules/style/python-reviewer-decisions.md).
