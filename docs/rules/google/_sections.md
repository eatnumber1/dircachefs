# Google's style guides as rules

Each file in this directory is a stub for one section of Google's C++, Python
or Shell style guide. Google's rulings are law
([google-is-law](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/style/google-is-law.md)), and the guides stay
single-sourced in their pinned copy (`third_party/google_styleguide`, by
Google, CC-BY-3.0; see `docs/licenses.md`), so a stub holds no text of a
guide: its front matter, the section's title and a link. A reviewer reads a
section with `tools/bazel run //tools:google_section -- <source>`, the `source:`
of the stub, from the pinned copy and without a network.

`tools/bazel run //tools:google_stubs -- --write` writes the stubs, one per
section of the pinned guides, and the indexes that list them. The audience and
strength of each stub come from `audience.tsv`, the one table, assigned by hand.
A re-pin that adds a section writes a stub with no audience, and
`tools/repo_shape.py` fails until the table lists it.

## Google C++ Style Guide

<!-- rules: cpp -->

## Google Python Style Guide

<!-- rules: python -->

## Google Shell Style Guide

<!-- rules: shell -->
