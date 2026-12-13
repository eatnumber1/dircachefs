# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Repository rules for packages from an Alpine release branch (step 24.1).

    alpine_package(
        name = "alpine_linux_virt",
        branch = "v3.24",
        packages = ["linux-virt"],
    )

The pin is the branch. A stable branch carries one kernel series and one
major.minor of each tool for its life, so an Alpine update inside the branch
(a new kernel build, a tool's patch release) is taken as it comes and never
fails a test or a job. No package version appears in our tree.

`alpine_package` downloads the branch's signed APKINDEX.tar.gz files and
verifies them against the checked-in Alpine keys, in the same fetch that
downloads the apks (F895): it never resolves against an index fetched earlier,
because Alpine does not have long-lived versions (russ, 2026-11-13; README.md)
and an index that outlives its builds can name apks the mirror no longer has.
It takes the branch's current version of each named package (and, with
`closure`, of everything it depends on), downloads the apks, checks each one's
signature, the index's checksum of its control segment and its data hash, and
unpacks it under `root/`. `resolved.json` in each repository lists what was
taken.
All the work is done by apk.py with the hermetic interpreter from
rules_python (no host tools). Nothing is recorded in MODULE.bazel.lock.

Programs: Alpine's binaries are linked against musl, the host is glibc. A
package repository with `tools = {"name": "usr/bin/prog"}` also gets
`wrappers/name`, a script that runs `root/usr/bin/prog` through musl's own
loader (`root/lib/ld-musl-x86_64.so.1 --library-path ...`), and a target
`:name` for it (the wrapper as its file, the whole tree as runfiles). The
wrapper finds the tree from its own path, so it works from the external
directory, from a sandbox and from a runfiles tree alike; a genrule lists
`:root` next to the tool. `env` and `args` (with `{root}` for the tree's
absolute path) are set and passed for every tool of the repository.

Bazel only re-fetches a repository if its definition has changed, so a
developer keeps the tree they fetched until `bazel fetch --force
--repo=@alpine_NAME` (see README.md); a fresh checkout or CI run fetches
the branch's current packages. A refetch downloads its own index again and
resolves against that.
"""

_MIRROR = "https://dl-cdn.alpinelinux.org/alpine"

_PYTHON = Label("@python_3_12_x86_64-unknown-linux-gnu//:bin/python3")
_APK = Label("//third_party/alpine:apk.py")

# The checked-in Alpine release keys (keys/, README.md); a key is named by the
# last part of its file name.
_KEY_FILE = ("//third_party/alpine:keys/" +
             "alpine-devel@lists.alpinelinux.org-%s.rsa.pub")
_KEY_IDS = ["4a6a0840", "5261cecb", "6165ee59"]

def _release_keys(rctx):
    return [str(rctx.path(Label(_KEY_FILE % key_id))) for key_id in _KEY_IDS]

def _key_args(keys):
    args = []
    for key in keys:
        args += ["--key", key]
    return args

def _run(rctx, args, what):
    result = rctx.execute(
        [rctx.path(_PYTHON), rctx.path(_APK)] + args,
        timeout = 900,
    )
    if result.return_code != 0:
        fail("%s: %s" % (what, result.stderr.strip()))
    return result

def _base_url(mirror, branch, repo, arch):
    return "%s/%s/%s/%s" % (mirror, branch, repo, arch)

def _fetch_index(rctx, mirror, keys):
    """Downloads and verifies the branch's index into index.json.

    The index is downloaded with no sha256, so it must be fetched again, not
    served from the repository cache by URL (the invariant at the apk
    downloads below).
    """
    specs = []
    for repo in rctx.attr.repos:
        file = "APKINDEX-%s.tar.gz" % repo
        url = "%s/APKINDEX.tar.gz" % _base_url(
            mirror,
            rctx.attr.branch,
            repo,
            rctx.attr.arch,
        )
        if not rctx.download(url, file, allow_fail = True).success:
            fail(("the Alpine %s %s index could not be downloaded from %s: " +
                  "check the network, the branch name and the mirror") % (
                rctx.attr.branch,
                repo,
                url,
            ))
        specs.append("%s=%s" % (repo, file))
    _run(
        rctx,
        ["index"] + _key_args(keys) + [
            "--branch",
            rctx.attr.branch,
            "--out",
            "index.json",
        ] + specs,
        "verifying the Alpine %s index" % rctx.attr.branch,
    )

_BUILD = """\
package(default_visibility = ["//visibility:public"])

# `root/` is the merged, unpacked content of the packages (resolved.json
# lists them; index.json is the index they were resolved against); every
# file in it is a label, e.g. :root/boot/vmlinuz-virt.
exports_files(["index.json", "resolved.json"] + glob(["root/**"]))

filegroup(
    name = "root",
    srcs = glob(["root/**"], allow_empty = True),
)
"""

_APKS_BUILD = """
# The verified apks as downloaded (keep_apks), e.g. :apks for a test that
# needs a genuine signed package.
filegroup(
    name = "apks",
    srcs = glob(["apks/*.apk"]),
)
"""

_TOOL_BUILD = """
# Runs root/{path} through musl's loader (wrappers/{name}).
filegroup(
    name = "{name}",
    srcs = ["wrappers/{name}"],
    data = [":root"],
)
"""

_WRAPPER = """\
#!/bin/sh
# Generated by third_party/alpine/alpine.bzl. Runs the Alpine program
# root/{path}, linked against musl, on a glibc host through musl's loader.
# The tree is found from this script's path (no dirname: PATH may hold only
# wrappers), as a sibling of wrappers/; with
# no tree it must run nothing (an empty root would start the host's own
# /lib/ld-musl and /usr/bin programs).
root=$(cd "${0%/*}/../root" 2>/dev/null && pwd) || {
  echo "$0: cannot find root/ next to wrappers/ (wrapper moved?)" >&2
  exit 127
}
unset LD_PRELOAD
{env}exec "$root/lib/ld-musl-x86_64.so.1" \\
  --library-path "{lib}" \\
  "$root/{path}"{args} "$@"
"""

def _expand(text):
    return text.replace("{root}", "$root")

def _fill(template, values):
    for key, value in values.items():
        template = template.replace("{" + key + "}", value)
    return template

def _write_wrappers(rctx):
    if rctx.attr.tools:
        # musl's loader reads <its tree>/etc/ld-musl-x86_64.path when a
        # library is not in --library-path, and without the file falls back
        # to the host's /lib:/usr/local/lib:/usr/lib. Empty: a library
        # missing from the tree is an error, never a glibc library of the
        # host's.
        rctx.file("root/etc/ld-musl-x86_64.path", "")
    library_path = ":".join(["$root/" + d for d in rctx.attr.library_path])
    env = "".join([
        'export %s="%s"\n' % (k, _expand(v))
        for k, v in rctx.attr.env.items()
    ])
    args = "".join([' "%s"' % _expand(a) for a in rctx.attr.args])
    build = ""
    for name, path in rctx.attr.tools.items():
        values = {"args": args, "env": env, "lib": library_path, "path": path}
        wrapper = _fill(_WRAPPER, values)
        rctx.file("wrappers/" + name, wrapper, executable = True)
        build += _fill(_TOOL_BUILD, {"name": name, "path": path})
    return build

def alpine_package_impl(rctx, mirror, keys):
    """The alpine_package fetch, for a repository rule with its attributes.

    `mirror` is the URL of the mirror and `keys` the paths of the public keys
    the index and the apks must be signed by: alpine_package passes its
    mirror attribute and the checked-in Alpine keys, a test rule its own.
    """

    # The index is fetched here, in the fetch that downloads the apks: an
    # index kept from an earlier fetch can name an apk Alpine has deleted.
    _fetch_index(rctx, mirror, keys)
    args = ["resolve", "--index", "index.json"]
    for name in rctx.attr.packages:
        args += ["--name", name]
    if rctx.attr.closure:
        args.append("--closure")
    selected = json.decode(_run(
        rctx,
        args,
        "resolving %s" % ", ".join(rctx.attr.packages),
    ).stdout)

    branch = selected[0]["branch"]

    # Bazel's downloader fetches the apks, in parallel. No sha256 is passed (the
    # index and the apk's signature are what we trust). The F895 fix relies on
    # Bazel never serving such a download from its repository cache by URL. Read
    # in Bazel 9.2.0, DownloadManager.java (path in the note),
    # downloadInExecutor (:191): every cache read is inside
    # `if (checksum.isPresent())` (:240-322). download_cache_test covers a
    # file:// URL only; design note, "The cache invariant".
    pending = []
    for package in selected:
        url = "%s/%s/%s/%s/%s" % (
            mirror,
            branch,
            package["repo"],
            rctx.attr.arch,
            package["file"],
        )
        pending.append((package, url, rctx.download(
            url,
            "apks/" + package["file"],
            allow_fail = True,
            block = False,
        )))
    for package, url, waiter in pending:
        if not waiter.wait().success:
            fail(("%s could not be downloaded from %s, though the index " +
                  "fetched a moment ago lists it: check the network and the " +
                  "mirror (the mirror may have published a new build in " +
                  "between: fetch again).") % (
                package["file"],
                url,
            ))

    for package in selected:
        _run(
            rctx,
            ["unpack"] + _key_args(keys) + [
                "--apk",
                "apks/" + package["file"],
                "--checksum",
                package["checksum"],
                "--out",
                "root",
            ],
            "unpacking %s" % package["file"],
        )
    _run(rctx, ["finish", "--root", "root"], "fixing symlinks")
    if not rctx.attr.keep_apks:
        for package in selected:
            rctx.delete("apks/" + package["file"])

    resolved = sorted(
        [
            {
                "name": package["name"],
                "origin": package["origin"],
                "version": package["version"],
                "branch": branch,
                "repo": package["repo"],
            }
            for package in selected
        ],
        key = lambda package: package["name"],
    )
    rctx.file("resolved.json", json.encode_indent({
        "branch": branch,
        "packages": resolved,
    }) + "\n")
    build = _BUILD + _write_wrappers(rctx)
    if rctx.attr.keep_apks:
        build += _APKS_BUILD
    rctx.file("BUILD.bazel", build)
    rctx.file("MODULE.bazel", 'module(name = "%s")\n' % rctx.name)

def _alpine_package_impl(rctx):
    alpine_package_impl(rctx, rctx.attr.mirror, _release_keys(rctx))

ALPINE_PACKAGE_ATTRS = {
    "arch": attr.string(default = "x86_64"),
    "args": attr.string_list(
        doc = "Arguments put before the caller's for every tool; " +
              "{root} is the unpacked tree.",
    ),
    "branch": attr.string(
        mandatory = True,
        doc = "The Alpine release branch, e.g. v3.24: the whole pin.",
    ),
    "closure": attr.bool(
        default = False,
        doc = "Also take every package the named ones depend on.",
    ),
    "env": attr.string_dict(
        doc = "Environment variables set for every tool; {root} is " +
              "the unpacked tree.",
    ),
    "keep_apks": attr.bool(
        default = False,
        doc = "Keep the downloaded apks under apks/ and export them as " +
              "the filegroup :apks (signature_test uses one as its " +
              "genuine signed package) instead of deleting them. A " +
              "caller that takes $(location :apks) needs exactly one " +
              "apk: no `closure`, one package.",
    ),
    "library_path": attr.string_list(
        default = ["usr/lib", "lib"],
        doc = "Directories of the tree musl's loader searches.",
    ),
    "mirror": attr.string(default = _MIRROR),
    "packages": attr.string_list(
        mandatory = True,
        doc = "Binary package names (not origins): the branch's current " +
              "version of each is taken.",
    ),
    "repos": attr.string_list(
        default = ["main", "community"],
        doc = "The repositories of the branch whose indexes are merged; " +
              "the packages and their dependencies resolve across them.",
    ),
    "tools": attr.string_dict(
        doc = "Programs to run through musl's loader: {target name: " +
              "path of the program in the tree}.",
    ),
}

alpine_package = repository_rule(
    implementation = _alpine_package_impl,
    attrs = ALPINE_PACKAGE_ATTRS,
    doc = "Alpine packages of the branch's current versions, verified.",
)
