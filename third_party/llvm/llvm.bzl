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
        patchelf_debs = {"https://snapshot.debian.org/...deb": "<sha256>"},
    )

One repository holds everything a C/C++ action needs from outside the Bazel
workspace, so that the host contributes only its kernel, its libc and the
shell Bazel itself uses:

- LLVM's own release tarball (clang, lld, libc++, compiler-rt, the tools),
  laid out as toolchains_llvm's `BUILD.llvm_repo` expects, so toolchain.bzl
  hands the repository to toolchains_llvm as its toolchain root.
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
  own RUNPATH (patchelf, from Debian trixie, run through its glibc's loader).

The rule re-runs when any of its inputs changes: its attributes, this file,
extract.py, the hermetic Python and the template of
toolchains_llvm (README.md, "What triggers a refetch"). It returns
`repo_metadata(reproducible = True)`, so Bazel's repository contents cache
shares one fetch across output bases.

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

# The shared libraries the release's binaries load from lib/ ($ORIGIN/../lib
# RUNPATHs), as inputs of the toolchain's actions: without them an executor's
# tools load the image's copies (ICU 74, not our 72). Not `lib/*.so*`: it
# holds libclang-cpp (80 MB). One filegroup: splitting the compile's and the
# link's needs two labels in MODULE.bazel (gated), so a compile action also
# gets libxml2, ICU and liblzma, about 35.6 MB (libicudata 31.3 MB) of the
# 38 MB of unique content here.
_RUNTIME_FILEGROUP = """
filegroup(
    name = "runtime_libs",
    srcs = glob([
        "lib/libgcc_s.so.1",
        "lib/libicudata.so.72*",
        "lib/libicuuc.so.72*",
        "lib/liblzma.so.5*",
        "lib/libstdc++.so.6*",
        "lib/libxml2.so.2*",
        "lib/libz.so.1*",
    ]),
    visibility = ["//visibility:public"],
)
"""

# The configuration files and the runtime libraries as inputs of compile and
# link actions, through the template's `clang` filegroup, which both take. Not
# through toolchains_llvm's extra_compiler_files: those also become umbrellas
# of the toolchain's module map, and clang warns about each file that is one
# (//tools/warnings:umbrella_fixture).
_CFG_FILEGROUP = """
filegroup(
    name = "clang_cfg",
    srcs = [
        "bin/clang++.cfg",
        "bin/clang-cpp.cfg",
        "bin/clang.cfg",
        ":runtime_libs",
    ],
    visibility = ["//visibility:public"],
)
"""

# The template's filegroups of the tools that run on their own (the archiver,
# the assembler, objcopy and the others): toolchains_llvm has no hook for extra
# files of these actions, so their srcs get the runtime libraries here.
_TOOL_FILEGROUPS = {
    "ar": ["bin/llvm-ar"],
    "as": ["bin/clang", "bin/llvm-as"],
    "clang-apply-replacements": ["bin/clang-apply-replacements"],
    "clang-format": ["bin/clang-format"],
    "clang-tidy": ["bin/clang-tidy"],
    "dwp": ["bin/llvm-dwp"],
    "nm": ["bin/llvm-nm"],
    "objcopy": ["bin/llvm-objcopy"],
    "objdump": ["bin/llvm-objdump"],
    "profdata": ["bin/llvm-profdata"],
    "ranlib": ["bin/llvm-ranlib"],
    "readelf": ["bin/llvm-readelf"],
    "strip": ["bin/llvm-strip"],
    "symbolizer": ["bin/llvm-symbolizer"],
}

# The binaries that get the second RUNPATH entry: the tools of
# _TOOL_FILEGROUPS (but clang, which actions run by its own path) and
# the others toolchains_llvm links into its repository (its tool_paths ld
# and cpp are ld.lld and clang-cpp).
_TOOL_BINARIES = [
    "clang-apply-replacements",
    "clang-cpp",
    "clang-format",
    "clang-tidy",
    "clangd",
    "ld.lld",
    "llvm-ar",
    "llvm-as",
    "llvm-cov",
    "llvm-dwp",
    "llvm-nm",
    "llvm-objcopy",
    "llvm-objdump",
    "llvm-profdata",
    "llvm-ranlib",
    "llvm-readelf",
    "llvm-strip",
    "llvm-symbolizer",
]

def _with_runtime_libs(template):
    """The template's BUILD text with the libraries and .cfg files added."""
    for name, srcs in _TOOL_FILEGROUPS.items():
        old = 'filegroup(\n    name = "%s",\n    srcs = [%s],\n)' % (
            name,
            ", ".join(['"%s"' % src for src in srcs]) if len(srcs) == 1 else
            "\n" + "".join(['        "%s",\n' % src for src in srcs]) + "    ",
        )
        new = old.replace("],\n)", '] + [":runtime_libs"],\n)')
        if template.count(old) != 1:
            fail("the toolchains_llvm template has no filegroup %s of " % name +
                 "the shape llvm.bzl rewrites; update _TOOL_FILEGROUPS")
        template = template.replace(old, new)
    old = 'filegroup(\n    name = "clang",\n    srcs = [\n'
    if template.count(old) != 1:
        fail("the toolchains_llvm template has no filegroup clang of the " +
             "shape llvm.bzl rewrites")
    return template.replace(old, old + '        ":clang_cfg",\n')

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
    # script (its skip list) or changing the interpreter would not refetch
    # the repository. The patchelf packages are attributes, so changing one
    # refetches it.
    rctx.watch(_EXTRACT)
    rctx.watch(_PYTHON)

    template = _with_runtime_libs(rctx.read(_BUILD_TEMPLATE))
    rctx.file("BUILD.bazel", template.format(
        LLVM_VERSION = rctx.attr.llvm_major_version,
    ) + _RUNTIME_FILEGROUP + _CFG_FILEGROUP)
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

    # patchelf of Debian 13, run through its own glibc's loader (the host's
    # glibc is older), with its libraries from the unpacked packages only.
    for url, sha256 in rctx.attr.patchelf_debs.items():
        _unpack_deb(rctx, url, sha256, index, "patchelf_tree")
        index += 1
    tree = rctx.path("patchelf_tree")
    libraries = str(tree.get_child("usr/lib/x86_64-linux-gnu"))
    patchelf = [
        str(tree.get_child("usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2")),
        "--library-path",
        libraries,
        str(tree.get_child("usr/bin/patchelf")),
    ]
    runtime = rctx.path("runtime").realpath
    regular = []
    for lib in rctx.path("runtime").readdir():
        # A symlink's realpath is another file of the directory.
        if str(lib.realpath) == str(runtime.get_child(lib.basename)):
            regular.append(str(lib))
    if not regular:
        fail("no regular file among the runtime libraries to patch")
    result = rctx.execute(patchelf + ["--set-rpath", "$ORIGIN"] + regular)
    if result.return_code != 0:
        fail("patchelf: " + result.stderr)
    for lib in rctx.path("runtime").readdir():
        rctx.rename(lib, "lib/" + lib.basename)

    # The tools toolchains_llvm runs through symlinks of its own repository
    # (external/+toolchain+llvm_toolchain/bin/llvm-ar -> here).
    # Locally glibc takes $ORIGIN from /proc/self/exe, which resolves the
    # symlink, so $ORIGIN/../lib works there. On an executor the inputs are
    # materialized as plain files beside the symlink tree, $ORIGIN is the
    # symlink's directory and has no lib/: the second entry, relative to the
    # working directory of an action (the exec root), finds it.
    runpath = "$ORIGIN/../lib:external/%s/lib" % rctx.name.lstrip("@")
    patched = {}
    for name in _TOOL_BINARIES:
        real = rctx.path("bin/" + name).realpath
        if str(real) in patched:
            continue
        patched[str(real)] = True
        old = rctx.execute(patchelf + ["--print-rpath", real])
        if old.return_code != 0 or old.stdout.strip() != "$ORIGIN/../lib":
            fail("%s: RUNPATH %r is not $ORIGIN/../lib: %s" % (
                name,
                old.stdout.strip(),
                old.stderr,
            ))
        result = rctx.execute(patchelf + ["--set-rpath", runpath, real])
        if result.return_code != 0:
            fail("patchelf %s: %s" % (name, result.stderr))
    rctx.delete("runtime")
    rctx.delete("patchelf_tree")
    rctx.delete("debs")

    # What this fetch wrote is a function of the attributes and of the files
    # watched above: every download is pinned by sha256, extract.py and the
    # patchelf runs read nothing of the host's, and the release's tree is the
    # same for every output base. Bazel's repository contents cache therefore
    # serves it to every output base, so a cold lane does not extract the
    # release again.
    return rctx.repo_metadata(reproducible = True)

llvm_distribution = repository_rule(
    implementation = _llvm_distribution_impl,
    attrs = {
        "llvm_major_version": attr.string(mandatory = True),
        "patchelf_debs": attr.string_dict(
            mandatory = True,
            doc = "{URL of a .deb: sha256}: patchelf and the libraries it " +
                  "loads (libc6, libstdc++6, libgcc-s1), unpacked together " +
                  "for the fetch only.",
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
