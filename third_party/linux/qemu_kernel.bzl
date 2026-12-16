# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""qemu_kernel: the kernel of a QEMU guest, built from a kernel.org release.

`qemu_kernel(name, tarball, provides)` defines `:NAME` (the bzImage),
`:NAME_config` (its .config), `:NAME_fragment` (the Kconfig fragment of the
needs in `provides`), and `:NAME_config_test`, which checks that .config has
every option of those needs and of qemu/runner.config. Everything is built in:
`CONFIG_MODULES` is off (plan-2026-12-15.md, "russ's answers").
"""

load("@rules_cc//cc:defs.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")
load(":kernel_fragment.bzl", "NEED_TABLE", "kernel_fragment")
load(":linux.bzl", "linux_kernel")

# What LLVM=1 makes the kernel build run besides clang and ld.lld
# (linux.bzl's _LLVM_TOOLS): the archiver and the binutils of llvm.
_LLVM_TOOL_NAMES = [
    "llvm-ar",
    "llvm-nm",
    "llvm-objcopy",
    "llvm-objdump",
    "llvm-readelf",
    "llvm-strip",
]

_LLVM_BINUTILS = ["@dcfs_llvm//:bin/" + name for name in _LLVM_TOOL_NAMES]

# The tools besides linux.bzl's `_USED` that the build resolves, for the
# toolenv test: those above, lld, and what an x86-64 kernel runs besides the
# UML kernel's (below).
_EXTRA_USED = _LLVM_TOOL_NAMES + [
    "dd",
    "diff",
    "install",
    "ld.lld",
    "pahole",
    "python3",
    "sh",
]

# What an x86-64 kernel's build runs besides the UML kernel's: objtool, which
# it always builds, needs libelf (below) and `install` (its libsubcmd's
# Makefile), its sync check runs `diff`, the bzImage is padded with `dd`, and
# BTF (DEBUG_INFO_BTF) runs pahole, and resolve_btfids' libbpf runs
# scripts/bpf_doc.py with python3 (F1541: a tool of the kernel build only,
# linux.bzl's _ABSENT).
_TRIXIE = "//third_party/debian"
_OBJTOOL_NEEDS = [
    _TRIXIE + ":dd",
    _TRIXIE + ":diff",
    _TRIXIE + ":install",
    _TRIXIE + ":pahole",
    _TRIXIE + ":python3",
    _TRIXIE + ":trixie_python_tree",
]

# libelf.a of Debian calls two functions of elfutils' libeu.a, which no trixie
# package ships (qemu/eu_search.c): objtool is linked with this object.
_EU_SEARCH = "qemu/eu_search.c"

# The libelf, zlib and zstd of the trixie tree that objtool and resolve_btfids
# link statically, in two directories of links of their own: the tree's
# usr/include also holds glibc's headers, which must not come before the
# sysroot's (CPATH is searched first).
#
# 6.12's vdso Makefile runs checkundef.sh by name (`sh script`): the executor's
# /bin/sh, which the genrule's shell and make's already are (linux.bzl, the
# top docstring), goes on the PATH as `sh` and nothing else of its directory.
_SETUP = (
    'clang -c -o "$$work/eu_search.o" $(location %s)\n' % _EU_SEARCH +
    'host="$$exec_root/$(execpath %s:trixie_host_tree)"\n' % _TRIXIE +
    'mkdir "$$work/hostinc" "$$work/hostlib"\n' +
    'for h in libelf.h gelf.h nlist.h zlib.h zconf.h zstd.h zstd_errors.h ' +
    'zdict.h elfutils; do\n' +
    '  ln -s "$$host/usr/include/$$h" "$$work/hostinc/$$h"\n' +
    'done\n' +
    'for l in libelf.a libz.a libzstd.a; do\n' +
    '  ln -s "$$host/usr/lib/x86_64-linux-gnu/$$l" "$$work/hostlib/$$l"\n' +
    'done\n' +
    'mkdir "$$work/shell"\n' +
    'ln -s /bin/sh "$$work/shell/sh"\n' +
    'export PATH="$$PATH:$$work/shell"'
)

# Make's arguments of every `make` of an x86-64 kernel built by LLVM=1: clang
# compiles and ld.lld links, and the kernel's own host programs (fixdep,
# kconfig, objtool) are linked statically so that they need no libc of the
# host; CPATH and LIBRARY_PATH are where they find libelf and its libraries.
# SHELL is bash as the kernel's Makefiles ask; CONFIG_SHELL is sh.
_LLVM_TOOLCHAIN = (
    'LLVM=1 HOSTCC=clang MAKE="$$tools/make" SHELL=/bin/bash ' +
    'CONFIG_SHELL=/bin/sh HOSTLDFLAGS="-static -lz -lzstd ' +
    '$$work/eu_search.o" ' +
    'CPATH="$$work/hostinc" LIBRARY_PATH="$$work/hostlib" '
)

def qemu_kernel(
        name,
        tarball,
        release,
        boot_test,
        provides,
        exceptions,
        gone = None,
        visibility = None):
    """Defines the kernel `name`, its configuration check and its boot test.

    Args:
      name: of the bzImage target.
      tarball: label of the kernel.org tar.xz release.
      release: what `uname -r` of the kernel prints: the release of the pin.
      boot_test: name of the test that boots the kernel.
      provides: labels of files of `need | why` rows (qemu/provides.txt):
        the needs the kernel provides, all of them together.
      exceptions: labels of files of `CONFIG_X | why` rows
        (qemu/required_exceptions.txt): the options of required_options.txt
        the kernel does not have.
      gone: label of a file of `CONFIG_X | why` rows (qemu/gone_latest.txt):
        options of the need table that the kernel's Kconfig no longer has,
        because the series made the feature always on. The fragment leaves
        them out and the config check requires them absent.
      visibility: of the kernel's targets.
    """
    parts = release.split(".")
    if len(parts) != 3 or not all([part.isdigit() for part in parts]):
        fail("release %r of %s is not a stable MAJOR.MINOR.PATCH release" %
             (release, name))
    all_provides = name + "_provides.txt"
    native.genrule(
        name = name + "_provides",
        srcs = provides,
        outs = [all_provides],
        cmd = "cat $(SRCS) > $@",
        visibility = visibility,
    )
    kernel_fragment(
        name = name + "_fragment",
        provides_file = ":" + all_provides,
        runner = "qemu/runner.config",
        gone = gone,
    )
    linux_kernel(
        name = name,
        arch = "x86_64",
        base = "tinyconfig",
        tarball = tarball,
        fragments = [":" + name + "_fragment.config"],
        make_target = "bzImage",
        outputs = {"bzImage": "arch/x86/boot/bzImage"},
        toolchain = _LLVM_TOOLCHAIN,
        extra_tools = _LLVM_BINUTILS + _OBJTOOL_NEEDS,
        setup = _SETUP,
        setup_srcs = [_EU_SEARCH],
        extra_used = _EXTRA_USED,
        patches = [],
        visibility = visibility,
    )

    # Where each tool of the build resolves to: only declared inputs, but the
    # executor's /bin/sh as `sh`.
    cc_test(
        name = name + "_toolenv_test",
        size = "small",
        timeout = "short",
        srcs = ["uml_toolenv_test.cc"],
        data = [":" + name + "_toolenv"],
        env = {
            "TOOLENV": "$(rootpath :%s_toolenv)" % name,
            "TOOLENV_HOST_SH": "1",
        },
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        deps = [
            "//tools:script_test",
            "@absl//absl/algorithm:container",
            "@absl//absl/strings",
            "@googletest//:gtest_main",
        ],
    )
    cc_test(
        name = name + "_config_test",
        size = "small",
        timeout = "short",
        srcs = ["qemu_kernel_config_test.cc"],
        data = [
            ":" + all_provides,
            ":" + name + "_config",
            ":need_fragment",
            "required_options.txt",
            "qemu/runner.config",
            NEED_TABLE,
        ] + exceptions + ([gone] if gone else []),
        env = {
            "EXCEPTIONS": " ".join(["$(rootpath %s)" % e for e in exceptions]),
            "GONE": "$(rootpath %s)" % gone if gone else "",
            "KERNEL_CONFIG": "$(rootpath :%s_config)" % name,
            "NEED_FRAGMENT": "$(rootpath :need_fragment)",
            "NEED_TABLE": "$(rootpath %s)" % NEED_TABLE,
            "PROVIDES_FILE": "$(rootpath :%s)" % all_provides,
            "REQUIRED_OPTIONS": "$(rootpath required_options.txt)",
            "RUNNER_CONFIG": "$(rootpath qemu/runner.config)",
        },
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        deps = [
            "//tools:script_test",
            "@absl//absl/container:flat_hash_set",
            "@absl//absl/status:status_matchers",
            "@absl//absl/status:statusor",
            "@absl//absl/strings",
            "@googletest//:gtest_main",
        ],
    )

    # The kernel under TCG, as run-qemu.sh boots a guest, with today's QEMU.
    cc_test(
        name = boot_test,
        size = "medium",
        timeout = "moderate",
        srcs = ["qemu_boot_test.cc"],
        data = [
            ":" + name,
            ":qemu_boot_init",
            ":" + all_provides,
            "//test/env:qemu_system",
            "//test/env:qboot",
        ],
        env = {
            "QEMU_BOOT_INIT": "$(rootpath :qemu_boot_init)",
            "QEMU_BOOT_KERNEL": "$(rootpath :%s)" % name,
            "QEMU_BOOT_PROVIDES": "$(rootpath :%s)" % all_provides,
            "QEMU_BOOT_QBOOT": "$(rootpath //test/env:qboot)",
            "QEMU_BOOT_QEMU": "$(rootpath //test/env:qemu_system)",
            "QEMU_BOOT_RELEASE": release,
        },
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        deps = [
            ":qemu_boot_needs",
            "//test/qemu:cpio_newc",
            "//tools:script_test",
            "@absl//absl/status:status_matchers",
            "@absl//absl/status:statusor",
            "@absl//absl/strings",
            "@absl//absl/strings:str_format",
            "@absl//absl/time",
            "@googletest//:gtest_main",
        ],
    )
