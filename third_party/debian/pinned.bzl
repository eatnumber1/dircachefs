# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The Debian packages of this module, from its own checked-in lock.

rules_distroless's `apt` extension resolves the package sets of MODULE.bazel,
and pinned.json holds what it resolved: each package's address and sha256.
This extension makes the repositories from that file alone, so the build does
not use `apt`, which serves every module of a build at once and has one
address for a suite: a module that depends on this one and has another
snapshot of trixie would change our packages, or fail. See README.md, "The
lock".
"""

load("@rules_distroless//apt/private:translate_dependency_set.bzl", "translate_dependency_set")
load("@rules_distroless//apt/private:util.bzl", "util")

_LOCK = Label("//third_party/debian:pinned.json")

# The two targets of rules_distroless's own repository of a package that the
# package sets use, made the same way.
_DEB_BUILD = """\
load("@rules_distroless//apt/private:deb_postfix.bzl", "deb_postfix")

deb_postfix(
    name = "data",
    srcs = glob(["data.tar*"]),
    outs = ["content.tar.gz"],
    mergedusr = False,
    visibility = ["//visibility:public"],
)

filegroup(
    name = "control",
    srcs = glob(["control.tar.*"]),
    visibility = ["//visibility:public"],
)
"""

def _pinned_deb_impl(rctx):
    rctx.download_and_extract(
        url = rctx.attr.url,
        sha256 = rctx.attr.sha256,
    )
    rctx.file("BUILD.bazel", _DEB_BUILD)
    return rctx.repo_metadata(reproducible = True)

_pinned_deb = repository_rule(
    implementation = _pinned_deb_impl,
    attrs = {
        "sha256": attr.string(mandatory = True),
        "url": attr.string(mandatory = True),
    },
    doc = "One .deb: its data as a tar (`:data`) and its control files.",
)

def _pinned_impl(module_ctx):
    content = module_ctx.read(_LOCK)
    lock = json.decode(content)
    for key, package in lock["packages"].items():
        (uri,) = lock["sources"][package["suite"]]["uris"]
        _pinned_deb(
            name = util.sanitize(key),
            sha256 = package["sha256"],
            url = uri + "/" + package["filename"],
        )
    for dependency_set in lock["dependency_sets"]:
        translate_dependency_set(
            name = dependency_set,
            depset_name = dependency_set,
            lock_content = content,
        )
    return module_ctx.extension_metadata(reproducible = True)

pinned = module_extension(
    implementation = _pinned_impl,
    doc = "A repository for each package and each package set of pinned.json.",
)
