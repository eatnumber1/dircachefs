# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A repository that shows how Bazel treats a download with no sha256 (F895).

`download_cache_test` reads what it recorded. It downloads one file:// URL
twice in one fetch, with no sha256 and a different content each time, in both
call shapes of alpine.bzl (which uses https URLs): blocking, as the APKINDEX
downloads are, and `block = False` then `wait()`, as the apk downloads are,
both with allow_fail = True, as alpine.bzl passes it. It records all four reads
in observed.txt: if Bazel served a second download from its repository cache by
URL, the record would say `one` twice in a pair.
MODULE.bazel marks the repository dev_dependency = True, so a consumer of the
module never sees it.
"""

def _download_probe_impl(rctx):
    url = "file://%s" % rctx.path("source.txt")
    observed = ""
    for shape in ["blocking", "waiting"]:
        for index, content in enumerate(["one\n", "two\n"]):
            name = "%s%d.txt" % (shape, index)
            rctx.file("source.txt", content)
            if shape == "blocking":
                ok = rctx.download(url, name, allow_fail = True).success
            else:
                ok = rctx.download(
                    url,
                    name,
                    allow_fail = True,
                    block = False,
                ).wait().success
            if not ok:
                fail("could not download %s" % url)
            observed += rctx.read(name)
    rctx.file("observed.txt", observed)
    rctx.file("BUILD.bazel", 'exports_files(["observed.txt"])\n')
    rctx.file("MODULE.bazel", 'module(name = "%s")\n' % rctx.name)

download_probe = repository_rule(
    implementation = _download_probe_impl,
    doc = "Records the content of two downloads of one URL, changed between, " +
          "in each of two call shapes.",
)
