# The repository as a dependency

A module that depends on this repository and builds, as the root module, what
the repository has to offer another one: its toolchain, its packages and its
test harness. Bazel treats a dependency differently from the root module: it
refuses some extensions, ignores overrides and patches of modules, and does
not read `.bazelrc`. Each line of `targets.txt` is something that broke that
way.

```bash
cd test/non_root_module
../../tools/bazel build --target_pattern_file=targets.txt
```

CI analyzes the targets on every push (the job `static-analyzer`), which takes
about a minute and finds a refused extension, a wrong label
and a package that does not resolve. It builds nothing, so a patch that is
lost or a wrong path in a command shows only in the build above, which is run
by hand. So is `../../tools/bazel test //:bedrock_test`, which uses each public
library of [bedrock](../../bedrock/README.md); the analysis alone refuses a
library that is closed again. `//:clang_libraries_test` compiles Clang, about
3000 actions, and `//:readdir_command` prepares a kernel's source.

`MODULE.bazel` is the example of what such a module has to write. The three
lines that register the toolchain are part of it: a dependency's toolchains
come after those of the modules before it, so without them Bazel takes the
machine's compiler. `:toolchain` compiles with the pinned one only.

`bazel test //file_system/...` runs a guest test and pynfs in guests, on a file
system of this module's own (`file_system/file_system.bzl`). It is run by hand
too; the analysis alone refuses a part of the harness that is closed again.

This repository's `--config=asan` and the like do not exist here either, as
they are lines of its `.bazelrc`. A module copies the lines it needs, with
`--@dircachefs//tools/build_settings:sanitizer=asan` for the setting.
`@dircachefs//dcfs:main` builds that way.
