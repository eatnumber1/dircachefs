# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Analysis regressions for guest RAM selection.

Uses skylib analysistest's extra_target_under_test_aspects to inspect the
resolved sh_test attributes, without building or booting the guest.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")
load(":qemu_test.bzl", "MSAN_EXTRA_MEM")

_Guest = provider(fields = ["args", "tags"])

def _guest_impl(target, ctx):
    return [_Guest(args = ctx.rule.attr.args, tags = ctx.rule.attr.tags)]

_guest = aspect(implementation = _guest_impl)

def _memory_impl(ctx):
    env = analysistest.begin(ctx)
    guest = analysistest.target_under_test(env)[_Guest]
    index = guest.args.index("--mem")
    asserts.equals(env, str(ctx.attr.mem), guest.args[index + 1])
    asserts.true(
        env,
        "resources:memory:%d" % ctx.attr.reservation in guest.tags,
        "plain scheduling reservation must remain unchanged",
    )
    return analysistest.end(env)

_SANITIZER = str(Label("@bedrock//tools/build_settings:sanitizer"))
_COVERAGE = "//command_line_option:collect_code_coverage"

# One rule per build whose --mem differs: analysistest.make takes one
# configuration, and a rule can only be made at load time.
_ATTRS = {
    "mem": attr.int(mandatory = True),
    "reservation": attr.int(mandatory = True),
}

_plain_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "", _COVERAGE: False},
)

_asan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "asan", _COVERAGE: False},
)

_ubsan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "ubsan", _COVERAGE: False},
)

_msan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "msan", _COVERAGE: False},
)

_tsan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "tsan", _COVERAGE: False},
)

_coverage_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "", _COVERAGE: True},
)

_coverage_asan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "asan", _COVERAGE: True},
)

_coverage_ubsan_test = analysistest.make(
    _memory_impl,
    attrs = _ATTRS,
    extra_target_under_test_aspects = [_guest],
    config_settings = {_SANITIZER: "ubsan", _COVERAGE: True},
)

_MEMORY_TESTS = {
    "plain": _plain_test,
    "asan": _asan_test,
    "ubsan": _ubsan_test,
    "msan": _msan_test,
    "tsan": _tsan_test,
    "coverage": _coverage_test,
    "coverage_asan": _coverage_asan_test,
    "coverage_ubsan": _coverage_ubsan_test,
}

def memory_test_builds(name):
    """The labels of the tests memory_test(name) makes besides `name`."""
    return [
        ":%s_%s" % (name, build)
        for build in _MEMORY_TESTS
        if build != "plain"
    ]

def memory_test(name, target, plain, sanitized):
    """Pins the budget derived in README.md, "Sanitizer memory budget".

    `name` is the plain build's analysis test and `<name>_<build>` the others,
    each re-analysing the target under that build's flags, so a build that is
    not the invoking one (the gate builds plain only) is still checked.
    Explicit BUILD calls let the history checker credit each test separately.
    The unit fixture stays in this package because production units are
    private.
    """
    expected = {
        "plain": plain,
        "asan": sanitized,
        "ubsan": sanitized,
        "msan": sanitized + MSAN_EXTRA_MEM,
        "tsan": sanitized + MSAN_EXTRA_MEM,
        "coverage": plain + 256,
        "coverage_asan": sanitized + 256,
        "coverage_ubsan": sanitized + 256,
    }
    for build, rule in _MEMORY_TESTS.items():
        rule(
            name = name if build == "plain" else "%s_%s" % (name, build),
            size = "small",
            timeout = "short",
            target_under_test = target,
            mem = expected[build],
            reservation = plain + 100,
        )
