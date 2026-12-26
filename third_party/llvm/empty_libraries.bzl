# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A repository of empty cc_library targets, for the overlay's optional deps."""

def _impl(rctx):
    rctx.file("BUILD.bazel", 'load("@rules_cc//cc:defs.bzl", "cc_library")\n' + "".join([
        '\ncc_library(name = "%s", visibility = ["//visibility:public"])\n' % library
        for library in rctx.attr.libraries
    ]))
    return rctx.repo_metadata(reproducible = True)

empty_libraries = repository_rule(
    implementation = _impl,
    attrs = {"libraries": attr.string_list(mandatory = True)},
)
