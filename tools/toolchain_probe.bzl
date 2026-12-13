# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The tools //tools:cc_toolchain_probe runs, in one place.

The genrule runs each of them under LD_DEBUG=libs and records its exit code;
//tools:toolchain_hermetic_test requires a record of every one, and its
self-check is given the same list.
"""

# Run as the toolchain's actions run them: through the symlinks of
# @llvm_toolchain's bin/ (external/toolchains_llvm++llvm+llvm_toolchain/bin),
# found next to $(AR).
TOOLCHAIN_BIN_TOOLS = [
    "clang-cpp",
    "clang-format",
    "clang-tidy",
    "clangd",
    "ld.lld",
    "llvm-ar",
    "llvm-cov",
    "llvm-dwp",
    "llvm-nm",
    "llvm-objcopy",
    "llvm-objdump",
    "llvm-profdata",
    "llvm-strip",
]

# Run by their path in @dcfs_llvm (toolchains_llvm links no symlink to them).
DCFS_LLVM_BIN_TOOLS = [
    "clang-apply-replacements",
    "llvm-as",
    "llvm-ranlib",
    "llvm-readelf",
    "llvm-symbolizer",
]

# Every record the checker requires: the compiler, which the genrule runs
# through $(CC) and a link, then the tools above.
PROBE_TOOLS = ["clang"] + TOOLCHAIN_BIN_TOOLS + DCFS_LLVM_BIN_TOOLS
