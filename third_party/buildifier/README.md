# buildifier (pinned)

Why: `//tools:format` formats the BUILD and `.bzl` files with it
(<https://github.com/bazelbuild/buildtools/tree/main/buildifier>), as
clang-format does the C and C++ files. It runs only through Bazel
(`//third_party/buildifier`), never from the host, with its default rewrites
and none of its lint warnings (`tools/format.cc`).

## Pin

- **buildifier v10.1.0** (the release of the buildozer beside it; Bazel
  repository `@buildifier`, an `http_file` of the static Linux amd64 binary).
  - URL: `https://github.com/bazelbuild/buildtools/releases/download/v10.1.0/buildifier-linux-amd64`
  - sha256: `31b6a8aa1e5c746696788f428729701770ad91925873d8256cb885c60e12c77e`
    (of a download on 2026-12-28; not compared with the digest that GitHub
    shows for the asset).

`third_party/buildifier/` holds only the alias `//third_party/buildifier`;
nothing of the binary is committed (docs/style.md, "No binary blobs").

## Updating the pin

1. Pick a release at <https://github.com/bazelbuild/buildtools/releases> and
   download its `buildifier-linux-amd64`.
2. `sha256sum` it; compare with the digest GitHub shows for the asset.
3. Update `urls` and `sha256` of `http_file(name = "buildifier")` in
   `MODULE.bazel`, and this file.
4. `tools/bazel mod deps --lockfile_mode=update`, then
   `tools/bazel run //tools:format`: another release may format the files
   differently.
