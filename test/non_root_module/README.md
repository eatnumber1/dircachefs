# The repository as a dependency

A module that depends on this repository and builds, as the root module, what
the repository has to offer another one: its toolchain, its packages and its
test harness. Bazel treats a dependency differently from the root module: it
refuses some extensions, ignores overrides and patches of modules, and does
not read `.bazelrc`. Each line of `targets.txt` is something that broke that
way.

```bash
cd test/non_root_module
bazel build --target_pattern_file=targets.txt
```

`MODULE.bazel` is the example of what such a module has to write. The three
lines that register the toolchain are part of it: a dependency's toolchains
come after those of the modules before it, so without them Bazel takes the
machine's compiler. `:toolchain` compiles with the pinned one only.
