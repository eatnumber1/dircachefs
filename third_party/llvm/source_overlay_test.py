# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for the pinned llvm-project source and its Bazel overlay wiring.

The source archive (`llvm-raw`) and the toolchain tarball (`dcfs_llvm`) are
two assets of one upstream tag, and the overlay's dependency repositories
are empty stubs: a second zlib, zstd or libpfm in the link would be a second
copy of a library (docs/rules/style/one-copy-of-each-library.md).

argv: module=<MODULE.bazel> pins=<tools/sbom/pins.json> bazelrc=<.bazelrc>
overlay=<overlay.bzl> stub=<stub/README.md> support_test=<support_test.cc>
"""

import ast
import json
import os
import re
import sys
import unittest

FILES = {}  # name -> path, filled from the command line in main()

# What the overlay's BUILD files name behind a select() that a flag switches
# off: llvm/BUILD.bazel (`@pfm//:pfm_external`, `@pfm//:pfm_system`, under
# `:pfm_external` and `:pfm_system`) and third-party/BUILD.bazel
# (`@llvm_zstd//:zstd` and `@llvm_zlib//:zlib-ng`, under `:llvm_zstd_enabled`
# and `:llvm_zlib_enabled`), read at llvmorg-22.1.8
# (utils/bazel/llvm-project-overlay). Bazel resolves the labels of every
# branch when it loads the package, so each repository has to exist.
STUBS = {
    "llvm_zlib": ["zlib-ng"],
    "llvm_zstd": ["zstd"],
    "pfm": ["pfm_external", "pfm_system"],
}

# What the overlay's llvm_library transition (overlay.bzl) sets so that the
# overlay picks the empty branches (llvm/BUILD.bazel: "Usage:
# `--@llvm-project//llvm:pfm=<disable|external|system>`"; third-party/
# BUILD.bazel: the bool_flags `llvm_enable_zstd` and `llvm_enable_zlib`).
OVERLAY_SETTINGS = {
    "@llvm-project//third-party:llvm_enable_zlib": False,
    "@llvm-project//third-party:llvm_enable_zstd": False,
    "@llvm-project//llvm:pfm": "disable",
}

STUB_PATH = "third_party/llvm/stub"
RULES_CC = "@rules_cc//cc:defs.bzl"
URL_PREFIX = "https://github.com/llvm/llvm-project/releases/download/"


def read(name):
    with open(FILES[name], encoding="utf-8") as f:
        return f.read()


def keywords(call):
    """The call's keyword arguments: a literal as its value, anything else (a
    name such as `ALPINE_BRANCH`) as its source text."""
    found = {}
    for k in call.keywords:
        if k.arg:
            try:
                found[k.arg] = ast.literal_eval(k.value)
            except ValueError:
                found[k.arg] = ast.unparse(k.value)
    return found


def module_calls():
    """[(dotted function name, keyword arguments)] of every call statement
    in MODULE.bazel, at the top level: `http_archive(...)` and
    `llvm.toolchain(...)` alike."""
    calls = []
    for node in ast.parse(read("module")).body:
        if not (isinstance(node, ast.Expr)
                and isinstance(node.value, ast.Call)):
            continue
        func = node.value.func
        if isinstance(func, ast.Attribute) and isinstance(
                func.value, ast.Name):
            name = func.value.id + "." + func.attr
        elif isinstance(func, ast.Name):
            name = func.id
        else:
            continue
        calls.append((name, keywords(node.value)))
    return calls


def calls_named(function):
    """{name: keyword arguments} of the MODULE.bazel calls of `function`."""
    return {kwargs["name"]: kwargs
            for name, kwargs in module_calls() if name == function}


def the_call(function, name):
    found = calls_named(function)
    if name not in found:
        raise AssertionError(
            "MODULE.bazel has no %s(name = %r)" % (function, name))
    return found[name]


class SourcePinTest(unittest.TestCase):
    """The llvm-project source is the toolchain's release, by tag."""

    def versions(self):
        """{where: version} of every place MODULE.bazel and pins.json name
        the LLVM release."""
        raw = the_call("http_archive", "llvm-raw")
        (url,) = raw["urls"]
        source = re.fullmatch(
            re.escape(URL_PREFIX) + r"llvmorg-([0-9.]+)/llvm-project-([0-9.]+)"
            r"\.src\.tar\.xz", url)
        self.assertIsNotNone(source, url)
        tarball = re.fullmatch(
            re.escape(URL_PREFIX) + r"llvmorg-([0-9.]+)/LLVM-([0-9.]+)"
            r"-Linux-X64\.tar\.xz",
            the_call("llvm_distribution", "dcfs_llvm")["url"])
        self.assertIsNotNone(tarball)
        pin = json.loads(read("pins"))["toolchain_runtime"]["llvm-project"]
        toolchain = the_call("llvm.toolchain", "llvm_toolchain")
        return {
            "llvm-raw tag": source.group(1),
            "llvm-raw file": source.group(2),
            "llvm-raw strip_prefix": raw["strip_prefix"],
            "dcfs_llvm tag": tarball.group(1),
            "dcfs_llvm file": tarball.group(2),
            "toolchains_llvm llvm_version": toolchain["llvm_version"],
            "pins.json version": pin["version"],
            "pins.json tag": pin["tag"],
        }

    def test_the_source_archive_is_the_toolchains_release(self):
        found = self.versions()
        version = found["dcfs_llvm tag"]
        self.assertEqual(
            {"llvm-raw tag": version, "llvm-raw file": version,
             "llvm-raw strip_prefix": "llvm-project-%s.src" % version,
             "dcfs_llvm tag": version, "dcfs_llvm file": version,
             "toolchains_llvm llvm_version": version,
             "pins.json version": version,
             "pins.json tag": "llvmorg-" + version},
            found)

    def test_the_archive_is_pinned_by_sha256(self):
        self.assertRegex(the_call("http_archive", "llvm-raw")["sha256"],
                         r"\A[0-9a-f]{64}\Z")

    def test_the_sbom_names_the_source_as_the_toolchains_project(self):
        pins = json.loads(read("pins"))
        self.assertEqual(
            pins["toolchain_runtime"]["llvm-project"]["repo"],
            "https://github.com/llvm/llvm-project")
        self.assertEqual(
            pins["repository"]["llvm-raw"]["purl"],
            "pkg:github/llvm/llvm-project")

    def test_the_guest_test_names_the_pinned_version(self):
        # support_test.cc compares the version macros of the built source with
        # literals.
        major, minor, patch = self.versions()["dcfs_llvm tag"].split(".")
        for name, number in (("MAJOR", major), ("MINOR", minor),
                             ("PATCH", patch)):
            with self.subTest(macro=name):
                expected = "EXPECT_EQ(LLVM_VERSION_%s, %s);" % (name, number)
                self.assertIn(expected, read("support_test"))


class OverlayConfigTest(unittest.TestCase):
    """The overlay builds the X86 backend only, with its optional
    dependencies switched off."""

    def test_the_overlay_configures_the_x86_backend_only(self):
        # utils/bazel/configure.bzl: `targets` defaults to all 20 backends.
        configure = the_call("llvm_configure", "llvm-project")
        self.assertEqual(["X86"], configure["targets"])

    def test_the_overlays_optional_dependencies_are_switched_off(self):
        settings = None
        for node in ast.parse(read("overlay")).body:
            if (isinstance(node, ast.Assign)
                    and [t.id for t in node.targets] == ["_SETTINGS"]):
                settings = ast.literal_eval(node.value)
        self.assertEqual(OVERLAY_SETTINGS, settings)

    def test_no_flag_of_the_overlay_is_global(self):
        # A flag named in .bazelrc makes every command load @llvm-project
        # first: in an output base that has not fetched it, a command that
        # has nothing to do with LLVM fetches the source and runs
        # llvm_configure. The transition of overlay.bzl applies the settings
        # to the targets that use the overlay.
        self.assertNotIn("@llvm-project", read("bazelrc"))


class StubTest(unittest.TestCase):
    """The repositories the overlay names but must not build are empty."""

    def test_every_repository_the_overlay_names_has_a_stub(self):
        self.assertEqual(sorted(STUBS), sorted(
            calls_named("new_local_repository")))

    def test_each_stub_defines_only_empty_libraries(self):
        for name, targets in STUBS.items():
            with self.subTest(stub=name):
                stub = the_call("new_local_repository", name)
                self.assertEqual(STUB_PATH, stub["path"])
                body = ast.parse(stub["build_file_content"]).body
                loads = [n for n in body if n.value.func.id == "load"]
                libraries = [n for n in body if n.value.func.id == "cc_library"]
                self.assertEqual(len(body), len(loads) + len(libraries))
                self.assertEqual(
                    [[RULES_CC, "cc_library"]],
                    [[a.value for a in n.value.args] for n in loads])
                self.assertEqual(
                    targets,
                    [keywords(n.value)["name"] for n in libraries])
                for library in libraries:
                    self.assertEqual(
                        {"name", "visibility"}, set(keywords(library.value)),
                        "a stub library is empty: no srcs, hdrs, deps, "
                        "includes, defines or copts")

    def test_the_stub_directory_holds_only_its_readme(self):
        directory = os.path.dirname(os.path.realpath(FILES["stub"]))
        self.assertTrue(directory.endswith("/" + STUB_PATH), directory)
        self.assertEqual(["README.md"], os.listdir(directory))


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("module", "pins", "bazelrc", "overlay", "stub",
                           "support_test"):
            FILES[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
