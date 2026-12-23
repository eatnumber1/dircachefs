# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The licence texts of the release's notices (tools/release).

Each file of an upstream archive that holds a licence text is copied, byte for
byte, into one repository, because Bazel cannot name a file that an archive's
BUILD does not export, and abseil's and gloop's do not. The repository's
labels are the names components.txt uses.
"""

def _release_licences_impl(rctx):
    names = []
    for name, label in rctx.attr.files.items():
        # A Starlark string holds the file's bytes one to a character, so the
        # copy is exact whatever the text's encoding.
        rctx.file(name, rctx.read(rctx.path(label)), executable = False)
        names.append(name)
    rctx.file(
        "BUILD.bazel",
        "exports_files(%s, visibility = [\"//visibility:public\"])\n" %
        repr(sorted(names)),
    )
    return rctx.repo_metadata(reproducible = True)

release_licences = repository_rule(
    implementation = _release_licences_impl,
    attrs = {
        "files": attr.string_keyed_label_dict(
            allow_files = True,
            doc = "The name of each copy, and the label of the file it copies.",
        ),
    },
)
