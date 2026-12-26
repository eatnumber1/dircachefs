# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The LLVM toolchain as this module's own extension.

toolchains_llvm's `llvm` extension fails in any module but the root one. The
rule under it does not, so this extension calls that rule itself.
"""

load("@toolchains_llvm//toolchain:rules.bzl", "llvm_toolchain")

# Canonical labels: the strings are read in toolchains_llvm's repositories.
_ROOT = str(Label("@dcfs_llvm//:clang")).split(":")[0]
_SYSROOT = str(Label("@dcfs_llvm//sysroot"))

def _toolchain_impl(module_ctx):
    llvm_toolchain(
        name = "llvm_toolchain",
        cxx_standard = {"": "c++20"},
        llvm_version = "22.1.8",
        stdlib = {"": "builtin-libc++"},
        sysroot = {"linux-x86_64": _SYSROOT},
        toolchain_roots = {"": _ROOT},
    )
    return module_ctx.extension_metadata(reproducible = True)

toolchain = module_extension(implementation = _toolchain_impl)
