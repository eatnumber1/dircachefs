# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A repository that fetches alpine_package twice against a changing mirror.

`fresh_index_test` reads what it recorded (F896). The rule has the attributes
of alpine_package and runs the same fetch (alpine_package_impl) twice in one
fetch of its own, against a file:// mirror it writes with apk_fixture.py and
signs with the fixture's key: first a mirror whose only package is hello
1.0-r0, then one that has dropped it for hello 2.0-r0, as Alpine's mirror
does. A fetch that resolved against an index kept from the first would name
an apk the mirror no longer has and fail; the record says which version each
fetch resolved. MODULE.bazel marks the repository dev_dependency = True, so a
consumer of the module never sees it.
"""

load("//third_party/alpine:alpine.bzl", "ALPINE_PACKAGE_ATTRS", "alpine_package_impl")

_PYTHON = Label("@python_3_12_x86_64-unknown-linux-gnu//:bin/python3")
_FIXTURE = Label("//third_party/alpine:apk_fixture.py")

def _fresh_fetch_probe_impl(rctx):
    mirror = rctx.path("mirror")
    key = rctx.path("keys/test@example.org-00000000.rsa.pub")
    observed = ""
    for version in ["1.0-r0", "2.0-r0"]:
        result = rctx.execute([
            rctx.path(_PYTHON),
            rctx.path(_FIXTURE),
            "--out",
            mirror,
            "--branch",
            rctx.attr.branch,
            "--version",
            version,
            "--key",
            key,
        ])
        if result.return_code != 0:
            fail("writing the fixture mirror: " + result.stderr)
        alpine_package_impl(rctx, "file://%s" % mirror, [str(key)])
        resolved = json.decode(rctx.read("resolved.json"))
        observed += "".join([
            "%s %s\n" % (p["name"], p["version"])
            for p in resolved["packages"]
        ])
    rctx.file("observed.txt", observed)
    rctx.file(
        "BUILD.bazel",
        rctx.read("BUILD.bazel") + 'exports_files(["observed.txt"])\n',
    )

fresh_fetch_probe = repository_rule(
    implementation = _fresh_fetch_probe_impl,
    attrs = ALPINE_PACKAGE_ATTRS,
    doc = "alpine_package fetched twice against a mirror that changes.",
)
