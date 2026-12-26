# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""@llvm_toolchain, the C/C++ toolchain, as an extension of this module.

toolchains_llvm's own `llvm` extension fails in every module but the root one,
so a module that depends on this one could not load a single C++ target. The
repository rule under that extension has no such limit, and this extension
calls it. A module that depends on this one registers the toolchain itself,
first (README.md, "From another module").
"""

load("@toolchains_llvm//toolchain:rules.bzl", "llvm_toolchain")

# toolchains_llvm reads these strings in repositories of its own, where the
# name @dcfs_llvm means nothing: str() of a Label is the canonical name.
_TOOLCHAIN_ROOT = str(Label("@dcfs_llvm//:clang")).removesuffix(":clang")
_SYSROOT = str(Label("@dcfs_llvm//sysroot"))

def _toolchain_impl(module_ctx):
    llvm_toolchain(
        name = "llvm_toolchain",
        cxx_standard = {"": "c++20"},
        llvm_version = "22.1.8",
        stdlib = {"": "builtin-libc++"},
        sysroot = {"linux-x86_64": _SYSROOT},
        toolchain_roots = {"": _TOOLCHAIN_ROOT},
    )
    return module_ctx.extension_metadata(reproducible = True)

toolchain = module_extension(
    implementation = _toolchain_impl,
    doc = "Makes @llvm_toolchain from the release in @dcfs_llvm.",
)
