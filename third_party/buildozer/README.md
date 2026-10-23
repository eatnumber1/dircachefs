# buildozer (pinned)

Why: `//tools:test_first_tool` judges the BUILD file of a package at the
first commit of a slice, and Bazel cannot show the rules of a package that
does not load there (the test file needs what a later commit adds).
buildozer reads the file as syntax, without evaluating it: its `print`
commands give each statement's kind, label, lines, attributes and text
(<https://github.com/bazelbuild/buildtools/tree/main/buildozer>). It runs
only through Bazel (`//third_party/buildozer`), never from the host, and
only to print: the tool runs no command that edits a file.

## Pin

- **buildozer v10.1.0** (latest release as of 2026-10-23; Bazel repository
  `@buildozer`, an `http_file` of the static Linux amd64 binary).
  - URL: `https://github.com/bazelbuild/buildtools/releases/download/v10.1.0/buildozer-linux-amd64`
  - sha256: `3513b8b23619f5fb7ccad546e955af6e318475582ce7b6f2b47b634bd3b8dcbd`
    (the digest GitHub shows for the asset and a local download hashed
    agree).

`third_party/buildozer/` holds only the alias `//third_party/buildozer`;
nothing of the binary is committed (docs/style.md, "No binary blobs").

## Updating the pin

1. Pick a release at <https://github.com/bazelbuild/buildtools/releases> and
   download its `buildozer-linux-amd64`.
2. `sha256sum` it; compare with the digest GitHub shows for the asset.
3. Update `urls` and `sha256` of `http_file(name = "buildozer")` in
   `MODULE.bazel`, and this file.
4. `bazel mod deps --lockfile_mode=update`, then
   `bazel test //tools:test_first_test //tools:test_first_buildozer_test
   //tools:test_first_cli_test` (the second one runs the pinned binary).
