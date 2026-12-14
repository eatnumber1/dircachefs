# toolchains_llvm (patched)

Why: toolchains_llvm 1.11.1 writes the toolchain's Clang module map
(`module-x86_64-linux.modulemap`) with every file of its
`cxx_builtin_include_files` as an `umbrella` submodule, a thing that must be
a directory. That filegroup includes `llvm.extra_compiler_files`
(`@dcfs_llvm//:clang_cfg`: three .cfg files and the runtime libraries), so
every compile that reads the map (abseil's, which uses layering_check) printed
16 `-Wincomplete-umbrella` warnings. `-Werror` does not reach them: `.bazelrc`
leaves external sources out of it.

## Pin

toolchains_llvm 1.11.1 from the Bazel Central Registry, with
`single_version_override` in `MODULE.bazel` applying the patch here
(`patch_strip = 1`). When the version moves, check that the patch still
applies and whether upstream fixed it.

## Patches

- `0001-umbrella-only-directories.patch`: `system_module_map.bzl` emits an
  umbrella only for an entry that contains a builtin include directory
  (`include/c++`, `lib/clang/<v>/include`: the source directories of
  `cxx_builtin_include`) and leaves a file out, as its textual-header branch
  already leaves out a file outside the include prefixes. A .cfg or .so file
  is an input of the compile, not a header, so the map needs no entry for it.
  (`File.is_directory` cannot tell: it is false of a source directory.) The
  map now has the three umbrellas include/c++, lib/clang/22/include and the
  sysroot. `//tools/warnings:umbrella_fixture` compiles with layering_check
  and `-Werror=incomplete-umbrella`, and fails without the patch.

## Upstream

An issue would say: with `use_absolute_paths_llvm` off,
`llvm.extra_compiler_files` entries go into `cxx_builtin_include_files`, and
`system_module_map` (merkle_cache_v2 branch) writes each as `umbrella
"<file>"`; clang warns "umbrella directory ... not found
[-Wincomplete-umbrella]" per file per compile; only directories should be
umbrellas.
