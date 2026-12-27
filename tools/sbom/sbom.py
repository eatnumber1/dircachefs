# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The pins that tools/repo_shape.py reads.

The SBOM is //tools/sbom:sbom's; this goes when those two are C++.
"""

import ast
import json
import re


class SbomError(Exception):
    pass


def _literal(node):
    try:
        return ast.literal_eval(node)
    except ValueError:
        return None


def parse_module(text):
    """Returns (bazel_deps, repositories) from MODULE.bazel's text.

    bazel_deps: {name: version}. repositories: {name: kwargs} for the
    top-level http_archive / http_file calls.
    """
    deps, repos = {}, {}
    for node in ast.parse(text).body:
        if not (isinstance(node, ast.Expr) and isinstance(node.value, ast.Call)):
            continue
        call = node.value
        if not isinstance(call.func, ast.Name):
            continue
        kwargs = {k.arg: _literal(k.value) for k in call.keywords if k.arg}
        fn = call.func.id
        if fn == "bazel_dep":
            deps[kwargs["name"]] = kwargs["version"]
        elif fn in ("http_archive", "http_file"):
            repos[kwargs["name"]] = kwargs
    return deps, repos


def parse_overrides(text):
    """Returns {module: commit} of MODULE.bazel's git_override calls. Such a
    module is in no registry, so MODULE.bazel.lock does not name it."""
    out = {}
    for node in ast.parse(text).body:
        call = node.value if isinstance(node, ast.Expr) else None
        if (isinstance(call, ast.Call) and isinstance(call.func, ast.Name) and
                call.func.id == "git_override"):
            kwargs = {k.arg: _literal(k.value) for k in call.keywords if k.arg}
            out[kwargs["module_name"]] = kwargs["commit"]
    return out


def _repo_urls(kwargs):
    urls = kwargs.get("urls") or [kwargs.get("url")]
    return [u for u in urls if u]


def repo_version(name, kwargs, how):
    if how == "strip_prefix":
        prefix = kwargs.get(how)
        if not prefix:
            raise SbomError(f"{name}: no {how} to take a version from")
        m = re.match(r".*?-(?:v)?([0-9][^/]*|[0-9a-f]{40}|r[0-9]+)$", prefix)
        if not m:
            raise SbomError(f"{name}: no version in {how} {prefix!r}")
        return m.group(1)
    if how.startswith("url:"):
        for url in _repo_urls(kwargs):
            m = re.search(how[4:], url)
            if m:
                return m.group(1)
        raise SbomError(f"{name}: {how} matches none of {_repo_urls(kwargs)}")
    raise SbomError(f"{name}: unknown version rule {how!r}")


def parse_toolchain_debs(text):
    """Returns the debs.lock-style lines (`<file name> <sha256>`) of the .deb
    packages the llvm_distribution call in MODULE.bazel's text names."""
    lines = []
    for node in ast.parse(text).body:
        if not (isinstance(node, ast.Expr) and isinstance(node.value, ast.Call)
                and isinstance(node.value.func, ast.Name)
                and node.value.func.id == "llvm_distribution"):
            continue
        kwargs = {k.arg: _literal(k.value)
                  for k in node.value.keywords if k.arg}
        for attr in ("sysroot_debs", "runtime_debs"):
            for url in (kwargs.get(attr) or {}):
                lines.append(url.rsplit("/", 1)[1] + " -")
    return "\n".join(lines)


def parse_debs(debs_lock, sources_tsv):
    """Returns [(binary, source, version, source_version, distro)] for
    debs.lock's text (or parse_toolchain_debs's)."""
    table = {}
    for line in sources_tsv.splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split("\t")
        binary, source, version, source_version = fields[:4]
        distro = fields[4] if len(fields) > 4 else "bookworm"
        table[(binary, version.split(":", 1)[-1])] = (
            source, version, source_version, distro)
    out = []
    for line in debs_lock.splitlines():
        if not line.strip():
            continue
        filename = line.split()[0]
        binary, version, _arch = filename[: -len(".deb")].split("_")
        version = version.replace("%3a", "")
        if (binary, version) not in table:
            raise SbomError(
                f"{filename}: no row in debian_sources.tsv (binary package,"
                " source package, versions); fix: add a row for it to "
                "tools/sbom/debian_sources.tsv; see tools/sbom/README.md")
        source, full, source_version, distro = table[(binary, version)]
        out.append((binary, source, full, source_version, distro))
    return out


def parse_lock_versions(lock_text):
    """Returns {module: version} of the modules Bazel selected.

    MODULE.bazel.lock lists a MODULE.bazel file for every version considered
    but a source.json only for the selected one.
    """
    out = {}
    for url in json.loads(lock_text).get("registryFileHashes", {}):
        m = re.search(r"/modules/([^/]+)/([^/]+)/source\.json$", url)
        if m:
            if m.group(1) in out:
                raise SbomError(f"{m.group(1)}: two selected versions in MODULE.bazel.lock")
            out[m.group(1)] = m.group(2)
    return out


def graph_repos(graph_text):
    """Returns the external repositories (canonical names) of a label list."""
    repos = set()
    for line in graph_text.splitlines():
        m = re.match(r"@@([^/@]+)//", line.strip())
        if m:
            repos.add(m.group(1))
    return repos
