# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Debian packages by URL and sha256, from a checked-in lock.

One repository a package set, private to this module, so another module's
`apt` tags cannot change what a set holds.
"""

def _deb_set_impl(rctx):
    packages = json.decode(rctx.read(rctx.attr.lock))[rctx.attr.set]
    for name, pin in packages.items():
        rctx.download(pin["url"], name + "/package.deb", sha256 = pin["sha256"])
        rctx.extract(name + "/package.deb", output = name)
        rctx.delete(name + "/package.deb")
        data = [
            member.basename
            for member in rctx.path(name).readdir()
            if member.basename.startswith("data.tar")
        ]
        rctx.file(name + "/BUILD.bazel", """\
filegroup(name = "data", srcs = ["%s"], visibility = ["//visibility:public"])
""" % data[0])
    return rctx.repo_metadata(reproducible = True)

deb_set = repository_rule(
    implementation = _deb_set_impl,
    attrs = {
        "lock": attr.label(mandatory = True),
        "set": attr.string(mandatory = True),
    },
)
