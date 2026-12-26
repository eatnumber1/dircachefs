---
id: rule-macros-discouraged
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 50
layout: bullet
title: Macros are discouraged
index: style
index_order: 150
index_with: std-optional-string-view
index_label: macros are discouraged; a new one needs russ's approval (russ, 2026-10-19)
---

Macros are discouraged: use `constexpr`, a function or a template where one
can express it, and report a new macro to russ for approval instead of adding
it to `tools/approved_macros.txt`. //tools:approved_macros_test refuses an
unlisted macro.

<!-- background -->

**Macros are discouraged** (Google's guide says the same; russ, 2026-10-19:
"maybe I spoke too strongly. I'm not looking to fully ban all propositions of
a macro. Sometimes it's a significant improvement to have one (for example,
ASSIGN_OR_RETURN and RETURN_IF_ERROR are significant readability
improvements). But they're discouraged."). A new macro is justified only by a
significant improvement and needs russ's approval, which also settles its
name: the `DCFS_` prefix Google's guide asks for by default, or a name he
chooses ("if I'm granting an exception I'll likely want to exercise control
over the name it's given, so may choose to exempt the prefix rule too"). Names
that mirror Google-internal macros stay unprefixed (russ: "Unprefixed names
are allowed if they mirror Google internal names. RET_CHECK (and friends like
RET_CHECK_EQ), RETURN_IF_ERROR, ASSIGN_OR_RETURN, etc., all mirror Google
internal names."; then "All the google-internal names you just listed are
approved."). Header guards need no approval (russ: "Header guards are all
approved. You'll need a general way to exempt them from needing to appear in
the allowlist at all."), and `CONCAT` (bedrock/concat.h) stands on its own
(russ: "preprocessor concatenation is useful for many macros (maybe we only
have one, but it is generally useful). So maybe it should stand on its own and
get an exemption? I'd actually exempt it from the DCFS_ rule too and just call
it CONCAT"), and third-party macro names (FUSE_USE_VERSION, CHECK, LOG, ...)
are exempt from the rule and the prefix (russ: "Third-party macros (such as
FUSE_USE_VERSION, CHECK, LOG, etc.) are all exempt from the rule"): the list
marks them `third_party` and names the library, and the check never fires on a
macro defined in a third-party header. A helper used only to implement an
approved macro may be approved by the orchestrator (russ: "Internal helpers
are something you have my permission to approve on your own without asking
me"); any other new macro needs russ. Approving an existing macro reviews it
like a new one: its name must fit its current home and audience, and a
generally useful macro stands on its own (as `CONCAT` does) rather than hiding
in one user's header (russ, 2026-10-19: "Agreed"). The approved macros are
`tools/approved_macros.txt`, one name per line with the date and who approved
it, and it changes only by such a ruling. The approval is enforced by a scan:
`//tools:approved_macros_test` reads every C++ source of `dcfs/`, `bench/`,
`test/qemu/` and `tools/` (not the matchers' deliberately bad fixtures) and
fails on a macro that is neither on the list nor a header guard (`#ifndef N`
then `#define N` with no body as the file's first directives, closed by the
file's last `#endif`), and on a list entry nothing defines. `scan_covers_cxx`
in `tools/repo_shape.py` keeps every package in the scan. That is the approval
policy, one check; `cppcoreguidelines-macro-usage` is another and does not
depend on it (russ: "I knew cppcoreguidelines-macro-usage only covers some
kinds of macros. That one likely should go un-exempted, as it's calling out
macros that can be implemented using other language features instead ... but
also I want cppcoreguidelines-macro-usage in addition, with only obvious
allowances (third-party macros, etc.), so likely a much smaller or zero-sized
allowlist."). It reports a function-like, variadic or all-literal macro (not
one with `#` or `##` in its body, nor a non-literal constant, nor an empty
one), so a macro that `constexpr`, `consteval`, a function, a template or
`std::source_location` can express is converted, not approved. Its
`AllowedRegexp` matches no name (and `CheckCapsOnly` is false, without which
`AllowedRegexp` is not consulted at all), so the one clang-tidy run of a file
reports the approved macros too, and so does a run by hand;
`tools/style/verdict.cc` drops the findings of the names the list gives an
allowance (a field naming why no other language feature can express the macro;
a grant does not imply one) and fails an allowance that no finding names.
`readability-identifier-naming` wants the `DCFS_` prefix on every macro the
list does not mark `exempt` or `third_party`; that regex in `.clang-tidy` is
generated from the list by `bazel run //tools:approved_macros -- --write`, and
the test fails if they disagree. A new macro needs russ's approval: report it
instead of adding it to the list.
