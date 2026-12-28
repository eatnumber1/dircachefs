# The catalogue of helpers

What our headers declare for others to use, to be searched before a function,
type or macro is written again:

```sh
tools/bazel build --remote_download_outputs=toplevel //tools/helpers
bazel-bin/tools/helpers/helpers search "run a program and get its output"
bazel-bin/tools/helpers/helpers header bedrock/whole_file.h
```

`search` prints the few helpers that fit the text best, each with its header and
line, the Bazel target to depend on, its signature and the first sentence of its
comment. `header` prints all those of one header, the file without its bodies.

The catalogue is made by the build and linked into the program, so it is
current and nothing of it is checked in. Clang reads each header of a
`cc_library` as the build compiles it (`declared_helpers.h`); the headers are
those of our packages (`BUILD.bazel` lists them) and of what they depend on in
bedrock, fusewire and groundrules. A library of those three that nothing here
uses yet is not in it.

A word finds the same word in other forms (`file` finds `Files`), not one of the
same meaning, so ask again with the word that a name would have. An embedding
model could find the others, but in the three searches of our data on which it
was measured it did not earn its place
([report](/docs/plan/notes/embeddings-benchmark-2026-10-24/report.md)).
