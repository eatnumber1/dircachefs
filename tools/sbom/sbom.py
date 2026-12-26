# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""SBOMs and OSV ignore checks for dcfs (plan step 5.3).

OSV-Scanner does not read MODULE.bazel.lock, so the pins are written out as
CycloneDX SBOMs: shipped.cdx.json (what the dcfs binaries link; gates the
`osv` CI job), shipped-debs.cdx.json (the Debian packages in it, which OSV
matches by package, not by commit) and testonly.cdx.json (everything else;
informational).

The shipped set is the external repositories of the Bazel dependency graph
of //dcfs:main (//dcfs:linked_deps), the one binary that ships; each is a Bazel
module whose resolved version (MODULE.bazel.lock) and upstream git commit
are recorded in pins.json. OSV matches C/C++ projects by git commit only, and
the CLI takes commits only from git roots, so `git-roots` writes a detached
git root per shipped component (README.md). Test-only pins come from:

  * MODULE.bazel: every bazel_dep not shipped, and every http_archive /
    http_file;
  * third_party/debian/debs.lock: the Debian packages of the NFS rootfs
    (pkg:deb/debian/<source package>@<version>, the form OSV's Debian
    ecosystem matches; the binary-to-source table is debian_sources.tsv);
  * the Debian packages of the toolchain's sysroot and runtime libraries
    (the llvm_distribution call in MODULE.bazel, third_party/llvm), by the
    same table; the table's optional fifth column is the package's Debian
    release when it is not bookworm;
  * tools/agents/bazel_gate.py: the pinned Bazelisk (the one pin, which
    .github/ci/prepare.sh reads).

`pins.json` maps each pin to its purl; a pin without an entry is an error
(tools/sbom/sbom_test.py), so a new pin cannot slip past the scanner.
"""

import argparse
import ast
import datetime
import json
import os
import re
import subprocess
import sys
import tomllib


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


def parse_bazelisk(prepare_sh):
    # Its argument is the text of tools/agents/bazel_gate.py, which holds the pin.
    m = re.search(r'^PIN_VERSION = "v?([^"]+)"$', prepare_sh, re.M)
    if not m:
        raise SbomError("PIN_VERSION not found in tools/agents/bazel_gate.py")
    return m.group(1)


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


def graph_repo(name, pin):
    """The canonical name of a shipped pin: a module's, or an http_archive's."""
    return f"+http_archive+{name}" if pin.get("http_archive") else name + "+"


def check_graph(graph_text, pins):
    """Every linked repository is shipped or build-only, and vice versa.

    Returns the linked shipped module names.
    """
    shipped = {graph_repo(m, pin): m for m, pin in pins["shipped"].items()}
    build_only = set(pins["build_only"])
    repos = graph_repos(graph_text)
    if not repos:
        raise SbomError("the dependency graph (//dcfs:linked_deps) lists no external repository")
    for r in sorted(repos):
        if r not in shipped and r not in build_only:
            raise SbomError(
                f"{r} is linked into the dcfs binaries but has no entry under"
                " 'shipped' (or 'build_only') in tools/sbom/pins.json; "
                "fix: add it under 'shipped' or 'build_only' there; see "
                "tools/sbom/README.md")
    for r in sorted(set(shipped) | build_only):
        if r not in repos:
            raise SbomError(
                f"{r.rstrip('+')} is listed in tools/sbom/pins.json but"
                " //dcfs:linked_deps does not link it; fix: remove its entry "
                "from tools/sbom/pins.json; see tools/sbom/README.md")
    return sorted(shipped[r] for r in repos if r in shipped)


def shipped_component(module, pin, version, direct, pin_label=None):
    if pin["version"] != version:
        raise SbomError(
            f"{module}: pins.json says version {pin['version']} but"
            f" MODULE.bazel.lock resolved {version}: update the tag and commit"
            " in tools/sbom/pins.json")
    if not re.fullmatch(r"[0-9a-f]{40}", pin["commit"]):
        raise SbomError(f"{module}: commit {pin['commit']!r} is not a 40-digit git hash")
    m = re.fullmatch(r"https://github\.com/([^/]+)/([^/]+)", pin["repo"])
    if not m:
        raise SbomError(f"{module}: repo {pin['repo']!r} is not a github.com URL")
    if pin["osv"] not in ("records", "no-records"):
        raise SbomError(f"{module}: osv must be 'records' or 'no-records'")
    return {
        "type": "library",
        "name": pin.get("name", module),
        "version": version,
        "purl": f"pkg:github/{m.group(1)}/{m.group(2)}@{pin['commit']}",
        "externalReferences": [{"type": "vcs", "url": pin["repo"]}],
        "properties": [
            {"name": "dcfs:pin",
             "value": pin_label or ("bazel_dep:" if direct else "module:") + module},
            {"name": "dcfs:kind", "value": "code"},
            {"name": "dcfs:scope", "value": "shipped"},
            {"name": "dcfs:commit", "value": pin["commit"]},
            # Empty: upstream has no release that is this commit.
            {"name": "dcfs:tag", "value": pin.get("tag", "")},
            {"name": "dcfs:osv-matchable", "value": "true"},
            {"name": "dcfs:osv-records", "value": pin["osv"]},
            {"name": "dcfs:purl-type", "value": "github"},
        ],
    }


def write_git_roots(sbom, out_dir):
    """Writes one detached git root per component with a dcfs:commit.

    osv-scanner (scan source --include-git-root) reads HEAD of each git root
    it finds and asks OSV which advisories' git ranges contain that commit;
    no object database is needed. Returns the root directories.
    """
    roots = []
    for c in sbom["components"]:
        props = {p["name"]: p["value"] for p in c.get("properties", [])}
        if props.get("dcfs:purl-type") == "deb":
            continue  # scanned from the SBOM itself (shipped-debs.cdx.json)
        commit = props.get("dcfs:commit")
        if not commit or not re.fullmatch(r"[0-9a-f]{40}", commit):
            raise SbomError(f"{c['name']}: no dcfs:commit to write a git root for")
        git = os.path.join(out_dir, c["name"], ".git")
        os.makedirs(os.path.join(git, "objects"), exist_ok=True)
        os.makedirs(os.path.join(git, "refs"), exist_ok=True)
        with open(os.path.join(git, "HEAD"), "w", encoding="utf-8") as f:
            f.write(commit + "\n")
        url = c["externalReferences"][0]["url"]
        with open(os.path.join(git, "config"), "w", encoding="utf-8") as f:
            f.write("[core]\n\trepositoryformatversion = 0\n\tbare = false\n"
                    f'[remote "origin"]\n\turl = {url}\n')
        roots.append(os.path.join(out_dir, c["name"]))
    return roots


def _git_ls_remote(repo, patterns):
    return subprocess.run(["git", "ls-remote", repo] + patterns, check=True,
                          capture_output=True, text=True).stdout


def verify_commits(shipped_pins, ls_remote=_git_ls_remote):
    """Checks every pinned (tag, commit) against the upstream repository.

    Needs the network, so it is not part of the Bazel test: the osv CI job
    runs it. Annotated tags are peeled (the ^{} line is the commit).
    """
    problems = []
    for module, pin in sorted(shipped_pins.items()):
        if "tag" not in pin:
            continue  # the archive's URL names the commit, and its integrity
        tag = pin["tag"]
        out = ls_remote(pin["repo"], [f"refs/tags/{tag}", f"refs/tags/{tag}^{{}}"])
        refs = {}
        for line in (out or "").splitlines():
            sha, _, ref = line.partition("\t")
            refs[ref] = sha
        got = refs.get(f"refs/tags/{tag}^{{}}") or refs.get(f"refs/tags/{tag}")
        if got is None:
            problems.append(f"{module}: tag {tag} not found in {pin['repo']}")
        elif got != pin["commit"]:
            problems.append(f"{module}: tag {tag} moved: upstream {got}, pins.json {pin['commit']}")
    return problems


def deb_component(binary, source, full, source_version, distro,
                  scope="testonly", scope_note=None):
    """The SBOM entry of a Debian package. OSV's Debian advisories are per
    source package, so the entry is the source package and its version (the
    tsv column already carries the source's own epoch, or the binary's when
    Source: names none)."""
    sv = source_version
    props = [
        {"name": "dcfs:pin", "value": f"deb:{binary}"},
        {"name": "dcfs:kind", "value": "code"},
        {"name": "dcfs:osv-matchable", "value": "true"},
        {"name": "dcfs:purl-type", "value": "deb"},
    ]
    if scope == "shipped":
        props.append({"name": "dcfs:scope", "value": "shipped"})
        # The package is shipped in part: what part, from pins.json.
        props.append({"name": "dcfs:scope-note", "value": scope_note})
    return {
        "type": "library",
        "name": source,
        "version": sv,
        "purl": (f"pkg:deb/debian/{source}@{sv.replace(chr(58), '%3A')}"
                 f"?distro={distro}"),
        "properties": props,
    }


def build(module_text, lock_text, graph_text, debs_lock, sources_tsv,
          prepare_sh, pins):
    """Returns {"shipped": CycloneDX doc, "testonly": CycloneDX doc}."""
    deps, repos = parse_module(module_text)
    # Without the graph (the osv CI job has no Bazel build) every shipped
    # pin is used; //tools/sbom:sbom_test has already checked the pins
    # against the graph.
    linked = (check_graph(graph_text, pins) if graph_text is not None
              else sorted(pins["shipped"]))
    versions = parse_lock_versions(lock_text)
    shipped = []
    for module in linked:
        pin = pins["shipped"][module]
        if pin.get("http_archive"):
            if module not in repos:
                raise SbomError(
                    f"{module}: MODULE.bazel has no such http_archive; fix: "
                    "remove its entry from tools/sbom/pins.json; see "
                    "tools/sbom/README.md")
            shipped.append(shipped_component(
                module, pin,
                repo_version(module, repos[module], "strip_prefix"), False,
                pin_label="repository:" + module))
            continue
        if module in pins["bazel_dep"]:
            raise SbomError(
                f"{module} is shipped: remove it from 'bazel_dep' in "
                "tools/sbom/pins.json; fix: delete that bazel_dep entry; "
                "see tools/sbom/README.md")
        if module not in versions:
            raise SbomError(f"{module}: not selected in MODULE.bazel.lock")
        shipped.append(shipped_component(module, pin, versions[module],
                                         module in deps))
    # What the toolchain links into every binary (libc++, libc++abi, libunwind
    # and compiler-rt's builtins, statically): not a Bazel repository of the
    # graph, so pinned apart; its version is MODULE.bazel's llvm_version.
    llvm = re.search(r'llvm_version\s*=\s*"([^"]+)"', module_text)
    for name, pin in sorted(pins.get("toolchain_runtime", {}).items()):
        if llvm is None:
            raise SbomError("MODULE.bazel has no llvm_version for 'toolchain_runtime'")
        shipped.append(shipped_component(name, pin, llvm.group(1), False,
                                         pin_label="toolchain:" + name))
    comps = []

    def add(name, version, purl, pin, kind, osv):
        comps.append({
            "type": "library",
            "name": name,
            "version": version,
            "purl": f"{purl}@{version}",
            "properties": [
                {"name": "dcfs:pin", "value": pin},
                {"name": "dcfs:kind", "value": kind},
                {"name": "dcfs:osv-matchable", "value": "true" if osv else "false"},
                {"name": "dcfs:purl-type", "value": purl.split("/")[0][4:]},
            ],
        })

    for name, version in sorted(deps.items()):
        if name in pins["shipped"]:
            continue
        pin = pins["bazel_dep"].get(name)
        if pin is None:
            raise SbomError(
                f"bazel_dep {name}: no entry in tools/sbom/pins.json; fix: add "
                "one under \"bazel_dep\" (purl, kind); see "
                "tools/sbom/README.md")
        add(name, version, pin["purl"], f"bazel_dep:{name}", pin["kind"], False)

    for name, kwargs in sorted(repos.items()):
        if name in linked:
            continue
        pin = pins["repository"].get(name)
        if pin is None:
            raise SbomError(
                f"repository {name}: no entry in tools/sbom/pins.json; "
                "fix: add "
                "one under \"repository\" (purl, kind, version); see "
                "tools/sbom/README.md")
        version = repo_version(name, kwargs, pin["version"])
        add(pin["purl"].split("/")[-1], version, pin["purl"], f"repository:{name}",
            pin["kind"], False)

    if "bazelisk" not in pins["script"]:
        raise SbomError(
            "bazelisk: no entry in tools/sbom/pins.json; fix: add one under "
            "\"script\" (purl); see tools/sbom/README.md")
    add("bazelisk", parse_bazelisk(prepare_sh), pins["script"]["bazelisk"]["purl"],
        "script:bazelisk", "tool", False)

    toolchain_debs = parse_debs(parse_toolchain_debs(module_text), sources_tsv)
    # The Debian packages whose files are linked into the shipped binary
    # (glibc's startfiles, in libc6-dev: F1627) are shipped, scoped to those
    # files by their note in pins.json; the rest of the toolchain's
    # packages, and the NFS rootfs, are test-only.
    shipped_debs = pins.get("shipped_debs", {})
    for binary in sorted(shipped_debs):
        if not any(d[0] == binary for d in toolchain_debs):
            raise SbomError(
                f"pins.json lists {binary} as a shipped Debian package but"
                " the llvm_distribution call in MODULE.bazel has none; "
                "fix: delete "
                "it from shipped_debs in tools/sbom/pins.json; see "
                "tools/sbom/README.md")
    shipped_list = [d for d in toolchain_debs if d[0] in shipped_debs]
    for deb in shipped_list:
        shipped.append(deb_component(
            *deb, scope="shipped", scope_note=shipped_debs[deb[0]]))
    # A package of a lock that is the same .deb as a shipped one (the trixie
    # sets hold the sysroot's libc6-dev) is reported once, as shipped.
    for deb in parse_debs(debs_lock, sources_tsv) + [
            d for d in toolchain_debs if d[0] not in shipped_debs]:
        if deb not in shipped_list:
            comps.append(deb_component(*deb))

    # One entry per distinct (purl): binary packages of one source collapse.
    seen, unique = set(), []
    for c in comps:
        key = c["purl"]
        if key in seen:
            for u in unique:
                if u["purl"] == key:
                    u["properties"].append({"name": "dcfs:pin", "value": c["properties"][0]["value"]})
            continue
        seen.add(key)
        unique.append(c)
    return {
        "shipped": _doc("dcfs-shipped", shipped),
        "testonly": _doc("dcfs-testonly", unique),
    }


def _doc(name, components):
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {"component": {"type": "application", "name": name}},
        "components": components,
    }


def pins_covered(sbom):
    """The pins an SBOM covers; takes one document or build()'s pair."""
    if "shipped" in sbom:
        return pins_covered(sbom["shipped"]) | pins_covered(sbom["testonly"])
    return {p["value"] for c in sbom["components"] for p in c["properties"]
            if p["name"] == "dcfs:pin"}


def check_ignores(toml_text, today):
    """Returns a list of problems with osv-scanner.toml's ignores."""
    problems = []
    cfg = tomllib.loads(toml_text)
    for entry in cfg.get("IgnoredVulns", []):
        ident = entry.get("id", "<no id>")
        if not str(entry.get("reason", "")).strip():
            problems.append(f"{ident}: ignore has no reason")
        until = entry.get("ignoreUntil")
        if until is None:
            problems.append(f"{ident}: ignore has no ignoreUntil (expiry) date")
            continue
        if isinstance(until, datetime.datetime):
            until = until.date()
        if not isinstance(until, datetime.date):
            problems.append(f"{ident}: ignoreUntil is not a date: {until!r}")
        elif until < today:
            problems.append(f"{ident}: ignore expired on {until}")
    return problems


def main(argv):
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser(
        "generate",
        help="write shipped.cdx.json, shipped-debs.cdx.json and "
             "testonly.cdx.json")
    g.add_argument("--module", default="MODULE.bazel")
    g.add_argument("--lock", default="MODULE.bazel.lock")
    g.add_argument("--graph", default=None,
                   help="check the shipped pins against //dcfs:linked_deps"
                   " (bazel build //dcfs:linked_deps; bazel-bin/dcfs/linked_deps)")
    g.add_argument("--debs-lock", default="third_party/debian/debs.lock")
    g.add_argument("--debian-sources", default="tools/sbom/debian_sources.tsv")
    g.add_argument("--prepare-sh", default="tools/agents/bazel_gate.py",
                   help="the file with the Bazelisk pin (the name is older)")
    g.add_argument("--pins", default="tools/sbom/pins.json")
    g.add_argument("--out-dir", required=True)
    r = sub.add_parser("git-roots", help="write a detached git root per SBOM component")
    r.add_argument("--sbom", required=True)
    r.add_argument("--out-dir", required=True)
    v = sub.add_parser("verify-commits", help="check pinned tags against upstream (network)")
    v.add_argument("--pins", default="tools/sbom/pins.json")
    c = sub.add_parser("check-ignores")
    c.add_argument("--config", default="osv-scanner.toml")
    c.add_argument("--today", default=None, help="YYYY-MM-DD (default: today, UTC)")
    a = ap.parse_args(argv)
    read = lambda p: open(p, encoding="utf-8").read()
    try:
        if a.cmd == "generate":
            docs = build(read(a.module), read(a.lock),
                         read(a.graph) if a.graph else None, read(a.debs_lock),
                         read(a.debian_sources), read(a.prepare_sh),
                         json.loads(read(a.pins)))
            os.makedirs(a.out_dir, exist_ok=True)
            docs["shipped-debs"] = _doc("dcfs-shipped-debs", [
                c for c in docs["shipped"]["components"]
                if c["purl"].startswith("pkg:deb/")])
            for kind in ("shipped", "testonly", "shipped-debs"):
                path = os.path.join(a.out_dir, kind + ".cdx.json")
                with open(path, "w", encoding="utf-8") as f:
                    json.dump(docs[kind], f, indent=2, sort_keys=True)
                    f.write("\n")
                print(f"SBOM {path}: {len(docs[kind]['components'])} entries")
        elif a.cmd == "git-roots":
            roots = write_git_roots(json.loads(read(a.sbom)), a.out_dir)
            print(f"{len(roots)} git roots under {a.out_dir}")
        elif a.cmd == "verify-commits":
            problems = verify_commits({**json.loads(read(a.pins))["shipped"],
                                    **json.loads(read(a.pins)).get("toolchain_runtime", {})})
            for p in problems:
                print(f"pins.json: {p}", file=sys.stderr)
            return 1 if problems else 0
        else:
            today = (datetime.date.fromisoformat(a.today) if a.today
                     else datetime.datetime.now(datetime.timezone.utc).date())
            problems = check_ignores(read(a.config), today)
            for p in problems:
                print(f"osv-scanner.toml: {p}", file=sys.stderr)
            return 1 if problems else 0
    except SbomError as e:
        print(f"sbom: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
