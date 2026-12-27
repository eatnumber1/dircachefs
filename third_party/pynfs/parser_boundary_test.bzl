# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Keep syscall-driven file fixtures out of the host parser test.

The BUILD dependency is checked through an aspect, as in
test/qemu/memory_test.bzl, rather than by parsing BUILD text. This guards
the direct syscall dependency used by the file fixtures; it is not a proof
that arbitrary C++ code is kernel-independent. Skylib lib/unittest.bzl's
unittest.make accepts attrs for tests of rules. The implicit dependency is
defined here, beside the private parser target, not exposed for general use.
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")

_Dependencies = provider(fields = ["labels"])

def _dependencies_impl(target, ctx):
    return [_Dependencies(labels = [dep.label for dep in ctx.rule.attr.deps])]

_dependencies = aspect(implementation = _dependencies_impl)

def _parser_boundary_impl(ctx):
    env = unittest.begin(ctx)
    dependencies = ctx.attr._parser[_Dependencies].labels
    asserts.false(
        env,
        Label("@bedrock//bedrock:syscalls") in dependencies,
        "host parser fixtures must not call syscalls; " +
        "file-reader tests belong in qemu_cc_test",
    )
    return unittest.end(env)

parser_boundary_test = unittest.make(
    _parser_boundary_impl,
    attrs = {
        "_parser": attr.label(
            default = Label("//third_party/pynfs:pynfs_parser_test"),
            aspects = [_dependencies],
        ),
    },
)
