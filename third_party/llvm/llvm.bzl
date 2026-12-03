# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pinned LLVM distribution with its own sysroot and runtime (7.1b).

    llvm_distribution(
        name = "dcfs_llvm",
        url = "https://github.com/llvm/llvm-project/releases/download/...",
        sha256 = "...",
        strip_prefix = "LLVM-22.1.8-Linux-X64",
        llvm_major_version = "22",
        sysroot_debs = {"https://snapshot.debian.org/...deb": "<sha256>"},
        runtime_debs = {
            "https://snapshot.debian.org/...deb": [
                "<sha256>",
                "usr/lib/x86_64-linux-gnu",
            ],
        },
        patchelf = "@alpine_patchelf//:resolved.json",
    )

One repository holds everything a C/C++ action needs from outside the Bazel
workspace, so that the host contributes only its kernel, its libc and the
shell Bazel itself uses:

- LLVM's own release tarball (clang, lld, libc++, compiler-rt, the tools),
  laid out as toolchains_llvm's `BUILD.llvm_repo` expects, so MODULE.bazel
  hands the repository to toolchains_llvm as its `toolchain_root`.
  extract.py leaves out the static libraries of LLVM, MLIR and flang, lldb
  and the tools nothing here runs (9.7 of the 11.6 GB).
- `sysroot/`: the target's glibc headers and static libraries and the Linux
  UAPI headers, merged from pinned Debian packages (a package of its own with
  a `sysroot` filegroup, which is the shape toolchains_llvm's `sysroot` takes).
  `bin/clang.cfg` makes it the default sysroot of every clang invocation, and
  names the linker and the runtime libraries, so a configure script's probe
  (liburing's) sees the same headers and links the same way as the build.
- `lib/`: the shared libraries the release's binaries link besides libc
  (libstdc++, libgcc_s, zlib, libxml2 and what libxml2 loads: ICU and liblzma),
  from pinned Debian packages. The binaries' RUNPATH is `$ORIGIN/../lib`, so
  they find these before the host's. A RUNPATH applies to direct
  dependencies only, so the libraries that load others get `$ORIGIN` as their
  own RUNPATH (patchelf, from Alpine, run through musl's loader).

The rule re-runs when any of its inputs changes: its attributes, this file,
extract.py, the hermetic Python, the patchelf repository and the template of
toolchains_llvm (README.md, "What triggers a refetch").

See README.md for the pins and how to move them.
"""

_BUILD_TEMPLATE = Label("@toolchains_llvm//toolchain:BUILD.llvm_repo.tpl")
_PYTHON = Label("@python_3_12_x86_64-unknown-linux-gnu//:bin/python3")
_EXTRACT = Label("//third_party/llvm:extract.py")

# Flags for every clang the repository provides (clang.cfg; clang++.cfg adds
# the C++ library). The link-only ones sit between the markers that stop
# clang warning about an unused argument in a compile that does not link.
_CONFIG = """\
--sysroot=<CFGDIR>/../sysroot
--start-no-unused-arguments
-fuse-ld=lld
--rtlib=compiler-rt
--unwindlib=libunwind
%s--end-no-unused-arguments
"""

# The configuration files as inputs of compile and link actions
# (llvm.extra_compiler_files and extra_linker_files in MODULE.bazel).
_CFG_FILEGROUP = """
filegroup(
    name = "clang_cfg",
    srcs = [
        "bin/clang++.cfg",
        "bin/clang-cpp.cfg",
        "bin/clang.cfg",
    ],
    visibility = ["//visibility:public"],
)
"""

def _python(rctx, args, what):
    result = rctx.execute(
        [rctx.path(_PYTHON), "-I", rctx.path(_EXTRACT)] + args,
        timeout = 3600,
    )
    if result.return_code != 0:
        fail("%s: %s" % (what, result.stderr.strip()))

def _unpack_deb(rctx, url, sha256, index, output, strip_prefix = ""):
    deb = "debs/%d.deb" % index
    work = "debs/%d" % index
    rctx.download(url, deb, sha256 = sha256)
    rctx.extract(deb, output = work)  # the ar archive: control and data
    data = None
    for member in rctx.path(work).readdir():
        if member.basename.startswith("data.tar."):
            data = member
    if data == None:
        fail("%s: no data.tar.* member" % url)
    args = ["deb", data, output]
    if strip_prefix:
        args += ["--strip-prefix", strip_prefix]
    _python(rctx, args, "unpacking %s" % url)
    rctx.delete(work)
    rctx.delete(deb)

def _llvm_distribution_impl(rctx):
    # A path of a label is not watched by itself: without these, editing the
    # script (its skip list) or changing the interpreter or the patchelf
    # package would not refetch the repository.
    rctx.watch(_EXTRACT)
    rctx.watch(_PYTHON)
    rctx.watch(rctx.attr.patchelf)

    rctx.file("BUILD.bazel", rctx.read(_BUILD_TEMPLATE).format(
        LLVM_VERSION = rctx.attr.llvm_major_version,
    ) + _CFG_FILEGROUP)
    rctx.download(rctx.attr.url, "llvm.tar.xz", sha256 = rctx.attr.sha256)
    _python(
        rctx,
        ["llvm", "llvm.tar.xz", rctx.attr.strip_prefix, "."],
        "extracting the LLVM release",
    )
    rctx.delete("llvm.tar.xz")

    # The target sysroot, merged in package order (a later package's file
    # replaces an earlier one's).
    rctx.file("sysroot/BUILD.bazel", """\
# Generated by third_party/llvm/llvm.bzl.
filegroup(
    name = "sysroot",
    srcs = ["."],
    visibility = ["//visibility:public"],
)
""")
    index = 0
    for url, sha256 in rctx.attr.sysroot_debs.items():
        _unpack_deb(rctx, url, sha256, index, "sysroot")
        index += 1

    # Debian 13's packages are merged-usr: libc.so's linker script names
    # /lib/x86_64-linux-gnu/libc.so.6 and /lib64/ld-linux-x86-64.so.2.
    _python(rctx, ["usrmerge", "sysroot"], "merging the sysroot's /usr")
    rctx.file("bin/clang.cfg", _CONFIG % "")
    rctx.file("bin/clang-cpp.cfg", _CONFIG % "")
    rctx.file("bin/clang++.cfg", _CONFIG % "-stdlib=libc++\n")

    # The runtime libraries of the release's binaries, flattened into lib/.
    for url, spec in rctx.attr.runtime_debs.items():
        _unpack_deb(rctx, url, spec[0], index, "runtime", spec[1])
        index += 1
    patchelf = rctx.path(rctx.attr.patchelf).dirname.get_child(
        "wrappers",
    ).get_child("patchelf")
    runtime = rctx.path("runtime").realpath
    regular = []
    for lib in rctx.path("runtime").readdir():
        # A symlink's realpath is another file of the directory.
        if str(lib.realpath) == str(runtime.get_child(lib.basename)):
            regular.append(str(lib))
    if not regular:
        fail("no regular file among the runtime libraries to patch")
    result = rctx.execute([patchelf, "--set-rpath", "$ORIGIN"] + regular)
    if result.return_code != 0:
        fail("patchelf: " + result.stderr)
    for lib in rctx.path("runtime").readdir():
        rctx.rename(lib, "lib/" + lib.basename)
    rctx.delete("runtime")
    rctx.delete("debs")

llvm_distribution = repository_rule(
    implementation = _llvm_distribution_impl,
    attrs = {
        "llvm_major_version": attr.string(mandatory = True),
        "patchelf": attr.label(
            mandatory = True,
            allow_single_file = True,
            doc = "A file of the alpine_package repository that provides " +
                  "wrappers/patchelf.",
        ),
        "runtime_debs": attr.string_list_dict(
            doc = "{URL of a .deb: [sha256, directory of the package whose " +
                  "files go to lib/]}.",
        ),
        "sha256": attr.string(mandatory = True),
        "strip_prefix": attr.string(mandatory = True),
        "sysroot_debs": attr.string_dict(
            doc = "{URL of a .deb: sha256}, merged into sysroot/ in order.",
        ),
        "url": attr.string(mandatory = True),
    },
    doc = "LLVM's release plus a pinned Debian sysroot and runtime libraries.",
)
