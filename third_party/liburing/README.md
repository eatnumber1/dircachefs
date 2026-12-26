# liburing (patched)

Why: the testonly xfstests programs of the guest link liburing
(`third_party/xfstests/README.md`); no dcfs binary does (libfuse, which
did, left in F440).

## Pin

liburing 2.14: upstream's archive and the Bazel Central Registry's
`BUILD.bazel` for it, by an `http_archive` of `MODULE.bazel` that applies the
patch here. The archive's hash is the one in the registry's `source.json`. It
is no `bazel_dep`, because a patch to one is an override, and Bazel ignores
the overrides of every module but the root: liburing would not compile in a
module that depends on this one (`test/non_root_module`).

## Patches

- `0001-absolute-cc-for-configure.patch`: the module's `generate_headers`
  genrule runs `./configure` after `cd`-ing into the package directory, so
  the pinned clang's execroot-relative `$(CC)` is not found and every probe
  fails ("has_idtype_t no", and the generated `compat.h` then redefines
  `idtype_t`; step 7.1). The patch makes `CC` absolute and links the probes
  with the toolchain's lld and compiler-rt (`-fuse-ld=lld
  -rtlib=compiler-rt`), so no host `ld` and no host GCC file (`crtbeginS.o`,
  libgcc) is used.

## Updating the pin

Take the URL, the `strip_prefix` and both hashes from the new version's
`source.json` in the registry, and check whether the genrule still `cd`s
before `configure` (drop the patch if the registry fixed it). Verify with a build
that blocks the host compilers (`third_party/llvm/README.md`).
