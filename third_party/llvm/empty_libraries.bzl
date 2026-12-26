# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A repository of empty cc_library targets, one per name in `libraries`.

For a dependency that the LLVM overlay names and overlay.bzl switches off
(README.md, "The source overlay"). new_local_repository would need a `path`,
which Bazel resolves against the root module's workspace, so it finds nothing
when this repository is another module's dependency.
"""

_HEAD = """\
load("@rules_cc//cc:defs.bzl", "cc_library")

exports_files(["BUILD.bazel"])
"""

_LIBRARY = """
cc_library(name = "%s", visibility = ["//visibility:public"])
"""

def _empty_libraries_impl(rctx):
    rctx.file("BUILD.bazel", _HEAD + "".join([
        _LIBRARY % library
        for library in rctx.attr.libraries
    ]))
    return rctx.repo_metadata(reproducible = True)

empty_libraries = repository_rule(
    implementation = _empty_libraries_impl,
    attrs = {"libraries": attr.string_list(mandatory = True)},
    doc = "Empty cc_library targets for a dependency that is switched off.",
)
