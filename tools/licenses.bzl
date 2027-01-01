# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The licences of what a target of dcfs links."""

DECLARED = {
    "@@//": "PolyForm-Noncommercial-1.0.0",
    "@@abseil-cpp+": "Apache-2.0",
    "@@bedrock+": "PolyForm-Noncommercial-1.0.0",
    "@@bedrock++toolchain+llvm_release": "Apache-2.0 WITH LLVM-exception",
    "@@fsgauntlet+": "PolyForm-Noncommercial-1.0.0",
    "@@fusewire+": "PolyForm-Noncommercial-1.0.0",
    "@@gloop+": "Apache-2.0",
    "@@liburing+": "MIT",
    "@@ringwork+": "PolyForm-Noncommercial-1.0.0",
    "@@googletest+": "BSD-3-Clause",
    "@@protobuf+": "BSD-3-Clause",
    "@@re2+": "BSD-3-Clause",
    "@@simdjson+": "Apache-2.0",
    "@@zlib+": "zlib",
    "@@sqlite3+": "blessing",
    "@@fsgauntlet++http_archive+ltp": "GPL-2.0",
    "@@+http_archive+siphash": "CC0-1.0",
    "@@+http_archive+snapraid": "GPL-3.0-or-later",
    "@@+http_archive+valgrind": "GPL-3.0-or-later",
    "@@fsgauntlet++http_archive+cthon04": "BSD-2-Clause OR GPL-2.0-only",
    "@@fsgauntlet++http_archive+xfstests": "GPL-2.0",
    "@@fsgauntlet++http_archive+xfsprogs//:libhandle": "LGPL-2.1-only",
    "@@fsgauntlet++http_archive+xfsprogs//:xfs_headers": "GPL-2.0-only",
    "@@fsgauntlet++http_archive+xfsprogs//:staged_headers": "GPL-2.0-only",
    "@@fsgauntlet+//third_party/xfstests:acl_static": "LGPL-2.1-or-later",
    "@@fsgauntlet+//third_party/xfstests:attr_static": "LGPL-2.0-or-later",
    "@@fsgauntlet+//third_party/xfstests:gdbm_static": "GPL-3.0-or-later",
    "@@fsgauntlet+//third_party/xfstests:gdbm_compat_static": (
        "GPL-3.0-or-later"
    ),
    "@@fsgauntlet++http_archive+pynfs": "GPL-2.0",
    "@@fusewire++http_file+linux_uapi_fuse_h": "BSD-2-Clause",
    "@@fusewire+//third_party/linux_uapi:": "BSD-2-Clause",
    "@@fusewire+//fusewire:linux_uapi_fuse": "BSD-2-Clause",
    "@@//third_party/lkl:": "GPL-2.0-only",
    "@@//tools/kernel_proof:": "GPL-2.0-only",
    "@@//tools/kernel_proof:credential_calls": (
        "GPL-2.0-only OR PolyForm-Noncommercial-1.0.0"
    ),
    "@@//tools/kernel_proof:credential_calls_header": (
        "GPL-2.0-only OR PolyForm-Noncommercial-1.0.0"
    ),
    "@@//tools/kernel_proof:name_calls": (
        "GPL-2.0-only OR PolyForm-Noncommercial-1.0.0"
    ),
    "@@//tools/kernel_proof:name_calls_header": (
        "GPL-2.0-only OR PolyForm-Noncommercial-1.0.0"
    ),
    "@@+http_archive+llvm-raw": "Apache-2.0 WITH LLVM-exception",
    "@@+http_file+lkl_archive": "GPL-2.0-only",
    "@@gawk+": "GPL-3.0-or-later",
}

EXEMPT = {
    "@@+http_archive+xfsprogs//:libxfs/xfs_fs.h": (
        "LGPL-2.1, used only as section 5 of the licence leaves " +
        "unrestricted, which //tools/licence_use:tree_test proves " +
        "(docs/rules/licenses/lgpl-header-layouts.md)"
    ),
    "@@+http_archive+xfsprogs//:xfs_fs_header": (
        "the target of libxfs/xfs_fs.h alone, as above"
    ),
    "@@bazel_tools": (
        "Bazel's own tool repository: toolchain configuration labels, no " +
        "code in the binaries"
    ),
    "@@platforms": (
        "platform and constraint definitions: build configuration only"
    ),
    "@@rules_cc+": (
        "C++ build rules (link_extra_lib is an empty library by default): " +
        "no code in the binaries"
    ),
}
