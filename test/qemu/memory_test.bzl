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

_memory_test = analysistest.make(
    _memory_impl,
    attrs = {
        "mem": attr.int(mandatory = True),
        "reservation": attr.int(mandatory = True),
    },
    extra_target_under_test_aspects = [_guest],
)

def memory_test(name, target, plain, sanitized):
    """Pins the budget derived in README.md, "Sanitizer memory budget".

    Explicit BUILD calls let the history checker credit each test separately.
    The unit fixture stays in this package because production units are private.
    """
    _memory_test(
        name = name,
        size = "small",
        timeout = "short",
        target_under_test = target,
        mem = select({
            ":coverage_build": plain + 128,
            ":coverage_asan_build": sanitized + 256,
            ":coverage_ubsan_build": sanitized + 256,
            ":asan_build": sanitized,
            ":ubsan_build": sanitized,
            ":msan_build": sanitized + MSAN_EXTRA_MEM,
            "//conditions:default": plain,
        }),
        reservation = plain + 100,
    )
