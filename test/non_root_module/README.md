# The repository as a dependency

A module that depends on this repository, to see what works when the
repository is not the root module. The export of the test harness needs that.

```bash
cd test/non_root_module
bazel build -k //...
```

Measured on 2026-12-26 at 05c01fdd with Bazel 9.2.0, by hand: no test runs it.

- At 05c01fdd every target fails, `:toolchain` too, which uses nothing of the
  repository: toolchains_llvm's extension stops with "Only the root module can
  use the 'llvm' extension", and the repository registers its toolchains.
- With an extension of our own that calls the same rule (`llvm_toolchain` of
  `@toolchains_llvm//toolchain:rules.bzl`), the failure is gone.
- With that extension but without the registration below, only `:llvm_overlay`
  builds, and with the wrong compiler: `rules_cc` stands before `dircachefs` in
  `MODULE.bazel`, so Bazel takes the machine's gcc. The root module has to
  register the toolchain itself, and then all four build:

  ```starlark
  llvm = use_extension("@dircachefs//third_party/llvm:toolchain.bzl", "toolchain")
  use_repo(llvm, "llvm_toolchain")
  register_toolchains("@llvm_toolchain//:all")
  ```
- The Debian trees fail when the root module lists another snapshot of the
  suite `trixie` for itself: rules_distroless has one address for a suite in a
  whole build.
