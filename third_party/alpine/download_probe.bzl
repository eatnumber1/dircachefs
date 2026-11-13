# SPDX-License-Identifier: MIT
"""A repository that shows how Bazel treats a download with no sha256 (F895).

`download_cache_test` reads what it recorded. It downloads one file:// URL
twice in one fetch, with no sha256 and with block = False (the call shape of
alpine.bzl, which uses an https URL), with a different content each time, and
records both reads in observed.txt: if Bazel served the second download from
its repository cache by URL, the record would say `one` twice. MODULE.bazel
marks the repository dev_dependency = True, so a consumer of the module never
sees it.
"""

def _download_probe_impl(rctx):
    url = "file://%s" % rctx.path("source.txt")
    observed = ""
    for index, content in enumerate(["one\n", "two\n"]):
        rctx.file("source.txt", content)
        
        # The call shape of alpine.bzl: no sha256, not blocking, then wait.
        rctx.download(url, "download%d.txt" % index, block = False).wait()

        observed += rctx.read("download%d.txt" % index)
    rctx.file("observed.txt", observed)
    rctx.file("BUILD.bazel", 'exports_files(["observed.txt"])\n')
    rctx.file("MODULE.bazel", 'module(name = "%s")\n' % rctx.name)

download_probe = repository_rule(
    implementation = _download_probe_impl,
    doc = "Records the content of two downloads of one URL, changed between.",
)
