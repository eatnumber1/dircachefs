# The Linux Kernel Library's architecture (pinned)

The Linux Kernel Library (LKL, github.com/lkl/linux) is Linux built as a
library for a program: an architecture of its own, `arch/lkl`, without an MMU
and with one CPU, whose machine is a set of functions that the program gives.
Here it lets C sources of the kernel be compiled to LLVM bitcode that crux-llvm
can read (`tools/kernel_proof/README.md`): with `arch/x86` the same sources hold
assembly, which the tool refuses.

It is test-only: never built into a kernel that runs, never linked into dcfs.

## Pin

Commit 81e4bf92d7b9af95ddf37b11908824e6dc3f4913 of 2026-12-26, which is Linux
6.18.0 with `arch/lkl`. Declared in `MODULE.bazel` (`http_file` `lkl_archive`):

- **URL** `https://github.com/lkl/linux/archive/81e4bf92d7b9af95ddf37b11908824e6dc3f4913.tar.gz`
  (GitHub's archive of the full commit hash; 249 MiB).
- **sha256** `6cdf49abdc3e3e7099527f96583c418662b2e921d9f5d321d9db8609c35d3257`
  (`sha256sum` of the downloaded archive, 2026-12-26).

Of the archive `//third_party/lkl:arch_lkl` keeps `arch/lkl`, which is laid
over the kernel.org releases that the test guests run: the proofs are about
those, not about LKL's own copy of Linux.

## Patches

Each release needs a few lines to go with `arch/lkl`, in one patch for each:
`0001-linux-6.12.patch`, `0001-linux-6.18.patch` and `0001-linux-7.3.patch`.
Each says at its top what for. None touches a C source of the kernel.

## Moving it

1. For a point release of a kernel, nothing: the patch says so if it no longer
   fits.
2. For a new series, copy the newest patch, and mend what does not compile:
   `tools/bazel build //tools/kernel_proof:kernel_latest`.
3. For a new LKL commit, change the URL and the sha256 in `MODULE.bazel` and
   above, and drop from the patches what LKL has by then.

## Licence

GPL-2.0-only, as the kernel (`docs/licenses.md`). The patches are too.
