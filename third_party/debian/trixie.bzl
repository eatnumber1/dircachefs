# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The trixie host tools: what each debian_tool of trixie_host_tree runs.

Each wrapper is a path in the tree, plus the settings of the tools that need
them (QEMU's data directories, perl's modules). S1 of F1338
(docs/plan/notes/F1338-guest-distro/plan-2026-12-15.md); S2b moved the kernel
builds (third_party/linux/linux.bzl) to the kbuild tools.
"""

load(":debian.bzl", "debian_tool")

# The tools of the kernel builds (third_party/linux/linux.bzl `_USED`, and
# qemu_kernel.bzl's dd, diff and install), at their Debian paths.
_KBUILD = [
    "ar", "as", "basename", "bc", "bison", "cat", "chmod", "cmp", "cp", "cut",
    "date", "dd", "diff", "dirname", "echo", "env", "expr", "false", "find", "flex",
    "getconf", "grep", "gzip", "head", "install", "ld", "ln", "ls", "m4", "make",
    "mkdir", "mktemp", "mv", "nm", "nproc", "objcopy", "patch", "perl",
    "printf", "readlink", "rm", "rmdir", "sed", "sha1sum", "sort", "tail",
    "tar", "tee", "test", "touch", "tr", "true", "uname", "uniq", "wc",
    "xargs", "xz",
]

# Everything else, by the name it is run as.
_OTHERS = {
    "btrfs": "usr/bin/btrfs",
    "busybox": "usr/bin/busybox",
    "debugfs": "usr/sbin/debugfs",
    "dumpe2fs": "usr/sbin/dumpe2fs",
    "e2fsck": "usr/sbin/e2fsck",
    "awk": "usr/bin/gawk",
    "gawk": "usr/bin/gawk",
    "mke2fs": "usr/sbin/mke2fs",
    "mkfs.btrfs": "usr/sbin/mkfs.btrfs",
    "mkfs.xfs": "usr/sbin/mkfs.xfs",
    "pahole": "usr/bin/pahole",
    "patchelf": "usr/bin/patchelf",
    "qemu-img": "usr/bin/qemu-img",
    "qemu-system-x86_64": "usr/bin/qemu-system-x86_64",
    "xfs_repair": "usr/sbin/xfs_repair",
}

# mke2fs makes ext4 when argv[0] is mkfs.ext4 (M1).
_ARGV0 = {"mkfs.ext4": "mkfs.ext4"}

_PERL_CONFINE = """package DebianConfine;
BEGIN {
    my $root = $ENV{DEBIAN_TREE};
    @INC = grep { index($_, "$root/") == 0 } @INC;
    $^X = $ENV{DEBIAN_PERL};
}
1;
"""

_GAWK = {"env": {
    "AWKLIBPATH": "{root}/usr/lib/x86_64-linux-gnu/gawk",
    "AWKPATH": "{root}/usr/share/awk",
}}

# Programs that read data from a directory their build names under /usr.
_SETTINGS = {
    # One -L per data directory: trixie splits QEMU's firmware over
    # usr/share/qemu (qboot.rom, linuxboot, ...) and usr/share/seabios, and
    # one flag with a colon list does not work on the executor (M1). Debian's
    # QEMU loads the audio, chardev, display and USB backends as modules from
    # the directory named by QEMU_MODULE_DIR.
    "qemu-system-x86_64": {
        "args": [
            "-L",
            "{root}/usr/share/qemu",
            "-L",
            "{root}/usr/share/seabios",
        ],
        "env": {"QEMU_MODULE_DIR": "{root}/usr/lib/x86_64-linux-gnu/qemu"},
    },
    "bison": {"siblings": [":m4"], "env": {
        "BISON_PKGDATADIR": "{root}/usr/share/bison",
        "M4": "{bin}/m4",
    }},
    "flex": {"siblings": [":m4"], "env": {"M4": "{bin}/m4"}},
    # perl's built-in @INC names /etc/perl and /usr/..., which a loader-run
    # perl would read from the host, and $^X is /proc/self/exe, the loader.
    # PERL5LIB gives the tree's directories; DebianConfine (written beside the
    # wrapper, loaded by PERL5OPT) drops every @INC entry outside the tree and
    # makes $^X the wrapper, so system($^X, ...) runs perl again.
    "perl": {
        "env": {
            "DEBIAN_PERL": "{bin}/perl",
            "DEBIAN_TREE": "{root}",
            "PERL5LIB": ":".join([
                "{root}/usr/share/perl/5.40",
                "{root}/usr/lib/x86_64-linux-gnu/perl/5.40",
                "{root}/usr/share/perl5",
                "{root}/usr/lib/x86_64-linux-gnu/perl5/5.40",
                "{root}/usr/lib/x86_64-linux-gnu/perl-base",
            ]),
            "PERL5OPT": "-I{bin}/perl.d -MDebianConfine",
        },
        "files": {"DebianConfine.pm": _PERL_CONFINE},
    },
    # gawk's search paths for @include and -l default to the host's.
    "gawk": _GAWK,
    "awk": _GAWK,
}

def _all_tools():
    tools = dict(_OTHERS)
    for name in _KBUILD:
        tools[name] = "usr/bin/" + name
    tools["mkfs.ext4"] = tools["mke2fs"]
    return tools

# {wrapper name: path in the tree}.
HOST_TOOL_PATHS = _all_tools()

# The distinct programs the wrappers run, as tree paths (closure_check).
HOST_TOOL_PROGRAMS = sorted({p: None for p in HOST_TOOL_PATHS.values()})

def trixie_host_tools(tree):
    """Declares one debian_tool per host tool; returns their names."""
    for name, path in HOST_TOOL_PATHS.items():
        settings = _SETTINGS.get(name, {})
        debian_tool(
            name = name,
            tree = tree,
            path = path,
            argv0 = _ARGV0.get(name, ""),
            prefix_args = settings.get("args", []),
            siblings = settings.get("siblings", []),
            files = settings.get("files", {}),
            env = settings.get("env", {}),
            visibility = ["//visibility:public"],
        )
    return sorted(HOST_TOOL_PATHS)
