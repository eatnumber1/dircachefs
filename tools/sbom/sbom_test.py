# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for sbom.py: every pin has an SBOM entry, and the ignore checks."""

import datetime
import json
import os
import re
import sys
import tempfile
import unittest

import sbom

REPO = {}  # name -> path, filled from the command line in main()


def read(name):
    with open(REPO[name], encoding="utf-8") as f:
        return f.read()


def build(module=None, lock=None, graph=None, debs=None, sources=None,
          prepare=None, pins=None):
    """Returns sbom.build's {"shipped": doc, "testonly": doc}."""
    return sbom.build(
        read("module") if module is None else module,
        read("lock") if lock is None else lock,
        read("graph") if graph is None else graph,
        read("debs") if debs is None else debs,
        read("sources") if sources is None else sources,
        read("prepare") if prepare is None else prepare,
        json.loads(read("pins")) if pins is None else pins)


def components(docs=None):
    docs = docs or build()
    return docs["shipped"]["components"] + docs["testonly"]["components"]


class RealPins(unittest.TestCase):
    def test_every_pin_has_an_entry(self):
        covered = sbom.pins_covered(build())
        module = read("module")
        # Independent of sbom.parse_module: a regexp over the text.
        deps = set(re.findall(r'^bazel_dep\(\s*name\s*=\s*"([^"]+)"', module, re.M))
        repos = set(re.findall(
            r'^(?:http_archive|http_file)\(\s*name\s*=\s*"([^"]+)"',
            module, re.M))
        self.assertGreaterEqual(len(deps), 10)
        self.assertGreaterEqual(len(repos), 5)
        for d in deps:
            self.assertIn(f"bazel_dep:{d}", covered)
        for r in repos:
            self.assertIn(f"repository:{r}", covered)
        self.assertIn("script:bazelisk", covered)
        for line in read("debs").splitlines():
            if line.strip():
                binary = line.split("_")[0]
                self.assertIn(f"deb:{binary}", covered)

    def test_pins_json_has_no_entry_for_a_pin_that_is_gone(self):
        pins = json.loads(read("pins"))
        deps, repos = sbom.parse_module(read("module"))
        for name in pins["repository"]:
            self.assertIn(name, repos,
                          f"pins.json: repository {name} is not in MODULE.bazel")
        for name in pins["bazel_dep"]:
            self.assertIn(name, deps,
                          f"pins.json: bazel_dep {name} is not in MODULE.bazel")

    def test_debian_purls_are_osv_shaped(self):
        comps = build()["testonly"]["components"]
        debs = [c for c in comps if c["purl"].startswith("pkg:deb/debian/")]
        self.assertGreater(len(debs), 90)
        for c in debs:
            # The rootfs (third_party/debian) and the toolchain's UAPI
            # headers and glibc are trixie's; the toolchain's runtime
            # libraries (third_party/llvm) are bookworm's.
            bookworm = "+deb12" in c["purl"] or "~deb12" in c["purl"] or (
                "/zlib@" in c["purl"] and "1.2.13" in c["purl"])
            distro = "bookworm" if bookworm else "trixie"
            self.assertTrue(c["purl"].endswith("?distro=" + distro), c["purl"])
            self.assertNotIn(":", c["purl"].split("@", 1)[1].split("?")[0])
        # A binary package is matched under its source package's name.
        purls = {c["purl"] for c in comps}
        self.assertTrue(any(p.startswith("pkg:deb/debian/glibc@") for p in purls))
        self.assertFalse(any(p.startswith("pkg:deb/debian/libc6@") for p in purls))
        # The sysroot's and the runtime libraries' packages (llvm_distribution
        # in MODULE.bazel) are in the SBOM too, under their source packages.
        for source in ("linux", "libxml2", "icu", "gcc-12", "xz-utils", "zlib"):
            self.assertTrue(any(p.startswith(f"pkg:deb/debian/{source}@")
                                for p in purls), source)

    def test_versions_come_from_the_pins(self):
        purls = {c["purl"] for c in components()}
        self.assertIn("pkg:github/nektos/act@0.2.89", purls)
        self.assertIn("pkg:github/tlaplus/tlaplus@1.7.4", purls)

    def test_the_xfsprogs_archive_is_the_version_of_the_guests_xfsprogs(self):
        # libhandle is built from the xfsprogs tarball of MODULE.bazel into
        # t_immutable, which runs next to the guest's Debian xfsprogs: a
        # snapshot bump that moves one must move the other.
        archive = [c["version"] for c in components()
                   if c["purl"].startswith("pkg:generic/xfsprogs@")]
        self.assertEqual(1, len(archive), archive)
        rows = [line.split("\t") for line in read("sources").splitlines()
                if line.startswith("xfsprogs\t")]
        self.assertEqual(1, len(rows), rows)
        self.assertEqual(rows[0][3].split("-")[0], archive[0])

    def test_every_entry_says_whether_osv_can_match_it(self):
        for c in build()["testonly"]["components"]:
            props = {p["name"]: p["value"] for p in c["properties"] if p["name"] != "dcfs:pin"}
            self.assertIn(props["dcfs:osv-matchable"], ("true", "false"))
            self.assertEqual(props["dcfs:osv-matchable"] == "true",
                             c["purl"].startswith("pkg:deb/"))


# A repository with no entry in tools/sbom/pins.json (the refusal's text).
REPO_NO_ENTRY = ("repository %s: no entry in tools/sbom/pins.json; "
                 "fix: add one under \"repository\" (purl, kind, version); see "
                 "tools/sbom/README.md")


class MissingEntries(unittest.TestCase):
    def test_new_http_archive_without_entry_fails(self):
        module = read("module") + '\nhttp_archive(name = "brand_new", url = "https://x/brand_new-1.0.tar.gz", strip_prefix = "brand_new-1.0", sha256 = "00")\n'
        with self.assertRaises(sbom.SbomError) as cm:
            build(module=module)
        self.assertEqual(str(cm.exception), REPO_NO_ENTRY % "brand_new")

    def test_new_http_file_without_entry_fails(self):
        module = read("module") + '\nhttp_file(name = "some_jar", urls = ["https://x/download/v1.0/a.jar"], sha256 = "00")\n'
        with self.assertRaises(sbom.SbomError) as cm:
            build(module=module)
        self.assertEqual(str(cm.exception), REPO_NO_ENTRY % "some_jar")

    def test_new_bazel_dep_without_entry_fails(self):
        module = read("module") + '\nbazel_dep(name = "new_dep", version = "1.0")\n'
        with self.assertRaises(sbom.SbomError) as cm:
            build(module=module)
        self.assertEqual(
            str(cm.exception),
            "bazel_dep new_dep: no entry in tools/sbom/pins.json; fix: add one "
            "under \"bazel_dep\" (purl, kind); see tools/sbom/README.md")

    def test_deb_without_a_source_row_fails(self):
        debs = read("debs") + "newpkg_1.0-1_amd64.deb " + "0" * 64 + "\n"
        with self.assertRaises(sbom.SbomError) as cm:
            build(debs=debs)
        self.assertEqual(
            str(cm.exception),
            "newpkg_1.0-1_amd64.deb: no row in debian_sources.tsv (binary "
            "package, source package, versions); fix: add a row for it to "
            "tools/sbom/debian_sources.tsv; see tools/sbom/README.md")

    def test_deb_version_change_without_a_new_row_fails(self):
        first = read("debs").splitlines()[0].split()
        name = first[0].split("_")[0]
        debs = f"{name}_99.0-1_amd64.deb {first[1]}\n"
        with self.assertRaises(sbom.SbomError):
            build(debs=debs)

    def test_pins_json_entry_removed_fails(self):
        pins = json.loads(read("pins"))
        del pins["repository"]["pjdfstest"]
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(str(cm.exception), REPO_NO_ENTRY % "pjdfstest")


class RefusalTextTest(unittest.TestCase):
    """Each refusal's whole text, fix clause included: an author acts on it."""

    def test_bazelisk_without_an_entry_says_the_whole_fix(self):
        pins = json.loads(read("pins"))
        del pins["script"]["bazelisk"]
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(
            str(cm.exception),
            "bazelisk: no entry in tools/sbom/pins.json; fix: add one under "
            "\"script\" (purl); see tools/sbom/README.md")

    def test_linked_repo_without_an_entry_says_the_whole_fix(self):
        graph = read("graph") + "@@brand_x+//:lib\n"
        with self.assertRaises(sbom.SbomError) as cm:
            build(graph=graph)
        self.assertEqual(
            str(cm.exception),
            "brand_x+ is linked into the dcfs binaries but has no entry under "
            "'shipped' (or 'build_only') in tools/sbom/pins.json; fix: add it "
            "under 'shipped' or 'build_only' there; see tools/sbom/README.md")

    def test_pins_entry_the_graph_does_not_link_says_the_whole_fix(self):
        pins = json.loads(read("pins"))
        pins["shipped"]["ghostlib"] = {"version": "1.0", "commit": "0" * 40}
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(
            str(cm.exception),
            "ghostlib is listed in tools/sbom/pins.json but //dcfs:linked_deps "
            "does not link it; fix: remove its entry from "
            "tools/sbom/pins.json; see tools/sbom/README.md")

    def test_shipped_module_in_bazel_dep_says_the_whole_fix(self):
        linked = sorted(k for k in json.loads(read("pins"))["shipped"]
                        if k + "+" in sbom.graph_repos(read("graph")))
        pins = json.loads(read("pins"))
        pins["bazel_dep"][linked[0]] = {"purl": "pkg:x/y", "kind": "x"}
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(
            str(cm.exception),
            f"{linked[0]} is shipped: remove it from 'bazel_dep' in "
            "tools/sbom/pins.json; fix: delete that bazel_dep entry; see "
            "tools/sbom/README.md")


class Shipped(unittest.TestCase):
    """The shipped SBOM is what the Bazel graph of the binaries links."""

    def pins(self):
        return json.loads(read("pins"))

    def test_graph_lists_the_linked_repositories(self):
        # Guards the graph file itself: a genquery that went empty would make
        # every check below pass vacuously.
        repos = sbom.graph_repos(read("graph"))
        for r in ("abseil-cpp+", "sqlite3+", "gloop+", "+http_archive+siphash"):
            self.assertIn(r, repos)

    def test_every_external_repo_in_the_graph_is_accounted_for(self):
        pins = self.pins()
        shipped = {k + "+" for k in pins["shipped"]} | {"+http_archive+siphash"}
        build_only = set(pins["build_only"])
        for r in sbom.graph_repos(read("graph")):
            self.assertIn(r, shipped | build_only,
                          f"{r} is linked into the binaries but has no entry")

    def test_shipped_sbom_has_every_shipped_repo_and_nothing_else(self):
        docs = build()
        names = {c["name"] for c in docs["shipped"]["components"]
                 if not c["purl"].startswith("pkg:deb/")}
        expected = {r.removeprefix("+http_archive+").rstrip("+") for r in sbom.graph_repos(read("graph"))
                    if r not in self.pins()["build_only"]}
        self.assertEqual({self.pins()["shipped"][m].get("name", m)
                          for m in expected} | set(self.pins()["toolchain_runtime"]),
                         names)

    def test_the_toolchains_static_runtime_is_shipped(self):
        # libc++, libc++abi, libunwind and compiler-rt's builtins are in
        # every binary: llvm-project at the llvm_version of MODULE.bazel.
        by_name = {c["name"]: c for c in build()["shipped"]["components"]}
        llvm = by_name["llvm-project"]
        self.assertEqual(llvm["version"], "22.1.8")
        self.assertIn("ca7933e47d3a3451d81e72ac174dcb5aa28b59d1", llvm["purl"])

    def test_llvm_version_change_without_a_new_pin_fails(self):
        module = read("module").replace('llvm_version = "22.1.8"',
                                        'llvm_version = "22.1.9"')
        with self.assertRaisesRegex(sbom.SbomError, "llvm-project.*22.1.8"):
            build(module=module)

    def test_no_test_only_repo_is_in_the_shipped_sbom(self):
        docs = build()
        shipped_pins = sbom.pins_covered(docs["shipped"])
        testonly_pins = sbom.pins_covered(docs["testonly"])
        self.assertEqual(shipped_pins & testonly_pins, set())
        # The things only tests use must not be linked.
        graph = sbom.graph_repos(read("graph"))
        for r in ("googletest+", "google_benchmark+", "pjdfstest", "tla2tools",
                  "act", "rules_python+"):
            self.assertNotIn(r, graph)
        shipped_debs = set(json.loads(read("pins"))["shipped_debs"])
        for c in docs["shipped"]["components"]:
            pins = [p["value"] for p in c["properties"]
                    if p["name"] == "dcfs:pin"]
            for pin in pins:
                if pin.startswith("deb:"):
                    self.assertIn(pin[4:], shipped_debs)
            self.assertIn(("dcfs:scope", "shipped"),
                          {(p["name"], p["value"]) for p in c["properties"]})

    def test_the_sysroots_glibc_startfiles_are_the_only_shipped_deb(self):
        # F1627: the binary links glibc dynamically, but a link takes the
        # startfiles Scrt1.o, crti.o and crtn.o of libc6-dev
        # (//tools:sysroot_objects_test): glibc is shipped as that scope and
        # no other Debian package is.
        docs = build()
        debs = [c["name"] for c in docs["shipped"]["components"]
                if c["purl"].startswith("pkg:deb/")]
        self.assertEqual(["glibc"], debs)
        glibc = [c for c in docs["shipped"]["components"]
                 if c["name"] == "glibc"]
        self.assertEqual(1, len(glibc))
        self.assertRegex(glibc[0]["purl"],
                         r"^pkg:deb/debian/glibc@2\.41-\d+(\.\d+)?\+deb13u\d+"
                         r"\?distro=trixie$")
        props = {(p["name"], p["value"]) for p in glibc[0]["properties"]}
        self.assertIn(("dcfs:scope", "shipped"), props)
        note = [v for k, v in props if k == "dcfs:scope-note"]
        self.assertEqual(1, len(note))
        for startfile in ("Scrt1.o", "crti.o", "crtn.o", "dynamic"):
            self.assertIn(startfile, note[0])
        # The test-only document keeps the rest of the toolchain's packages
        # and the rootfs's own glibc (libc6), but not the shipped pin.
        self.assertNotIn("deb:libc6-dev",
                         sbom.pins_covered(docs["testonly"]))
        self.assertIn("deb:libc6", sbom.pins_covered(docs["testonly"]))
        self.assertTrue(any(c["name"] == "icu"
                            for c in docs["testonly"]["components"]))

    def test_a_deb_in_a_lock_and_shipped_is_reported_once_as_shipped(self):
        # The trixie sets hold the sysroot's libc6-dev: the same .deb.
        line = [l for l in sbom.parse_toolchain_debs(read("module")).splitlines()
                if l.startswith("libc6-dev_")][0]
        docs = build(debs=read("debs") + line + "\n")
        self.assertIn("deb:libc6-dev", sbom.pins_covered(docs["shipped"]))
        self.assertNotIn("deb:libc6-dev", sbom.pins_covered(docs["testonly"]))

    def test_a_shipped_deb_the_module_does_not_have_fails(self):
        pins = self.pins()
        pins["shipped_debs"] = {"libnotthere-dev": "x"}
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(
            str(cm.exception),
            "pins.json lists libnotthere-dev as a shipped Debian package but "
            "the llvm_distribution call in MODULE.bazel has none; fix: delete "
            "it from shipped_debs in tools/sbom/pins.json; see "
            "tools/sbom/README.md")

    def test_a_deb_is_not_given_a_git_root(self):
        docs = build()
        with tempfile.TemporaryDirectory() as out:
            roots = sbom.write_git_roots(docs["shipped"], out)
        self.assertEqual(len(roots), len(
            [c for c in docs["shipped"]["components"]
             if not c["purl"].startswith("pkg:deb/")]))

    def test_without_a_graph_every_shipped_pin_is_used(self):
        docs = sbom.build(read("module"), read("lock"), None, read("debs"),
                          read("sources"), read("prepare"), self.pins())
        self.assertEqual(docs["shipped"], build()["shipped"])

    def test_a_new_linked_repo_without_an_entry_fails(self):
        graph = read("graph") + "@@brand_new_lib+//lib:thing\n"
        with self.assertRaises(sbom.SbomError) as cm:
            build(graph=graph)
        self.assertEqual(
            str(cm.exception),
            "brand_new_lib+ is linked into the dcfs binaries but has no entry "
            "under 'shipped' (or 'build_only') in tools/sbom/pins.json; fix: "
            "add it under 'shipped' or 'build_only' there; see "
            "tools/sbom/README.md")

    def test_a_shipped_entry_nothing_links_fails(self):
        graph = "\n".join(l for l in read("graph").splitlines()
                          if not l.startswith("@@gloop+"))
        with self.assertRaises(sbom.SbomError) as cm:
            build(graph=graph)
        self.assertEqual(
            str(cm.exception),
            "gloop is listed in tools/sbom/pins.json but //dcfs:linked_deps "
            "does not link it; fix: remove its entry from "
            "tools/sbom/pins.json; see tools/sbom/README.md")

    def test_shipped_entries_have_a_commit_and_a_github_purl(self):
        for c in build()["shipped"]["components"]:
            if c["purl"].startswith("pkg:deb/"):
                continue  # matched by package: test_the_sysroots_glibc_is_shipped
            props = {p["name"]: p["value"] for p in c["properties"]}
            self.assertRegex(props["dcfs:commit"], r"^[0-9a-f]{40}$")
            self.assertRegex(c["purl"], r"^pkg:github/[^/@]+/[^/@]+@" + props["dcfs:commit"] + "$")
            # An archive of a commit that no release is.
            self.assertEqual(c["name"] == "siphash", not props["dcfs:tag"])
            self.assertEqual(c["externalReferences"][0]["url"].split("/")[2], "github.com")

    def test_pins_version_must_equal_the_resolved_module_version(self):
        # The lock file records only the selected version's source.json.
        lock = read("lock").replace("/gloop/20260708.rc1/source.json",
                                    "/gloop/20260708.rc2/source.json")
        with self.assertRaisesRegex(sbom.SbomError,
                                    "gloop.*20260708.rc1.*20260708.rc2"):
            build(lock=lock)

    def test_module_missing_from_the_lock_fails(self):
        lock = json.loads(read("lock"))
        lock["registryFileHashes"] = {
            k: v for k, v in lock["registryFileHashes"].items()
            if "/gloop/20260708.rc1/source.json" not in k}
        with self.assertRaisesRegex(sbom.SbomError, "gloop"):
            build(lock=json.dumps(lock))

    def test_a_linked_archive_is_shipped_at_its_own_commit(self):
        by_name = {c["name"]: c for c in build()["shipped"]["components"]}
        commit = self.pins()["shipped"]["siphash"]["commit"]
        self.assertEqual(by_name["siphash"]["purl"],
                         f"pkg:github/veorq/SipHash@{commit}")
        with self.assertRaisesRegex(sbom.SbomError, "siphash.*" + "1" * 40):
            build(module=read("module").replace(commit, "1" * 40))
        with self.assertRaisesRegex(sbom.SbomError, "siphash.*http_archive"):
            build(module=read("module").replace('"siphash"', '"other"'))
        self.assertEqual([], sbom.verify_commits(
            {"siphash": self.pins()["shipped"]["siphash"]},
            ls_remote=lambda *_: self.fail("there is no tag to ask for")))

    def test_a_bad_commit_fails(self):
        pins = self.pins()
        pins["shipped"]["gloop"]["commit"] = "20260708.rc1"
        with self.assertRaisesRegex(sbom.SbomError, "gloop.*commit"):
            build(pins=pins)

    def test_a_module_in_both_scopes_fails(self):
        pins = self.pins()
        pins["bazel_dep"]["gloop"] = {"purl": "pkg:github/abseil/gloop", "kind": "code"}
        with self.assertRaises(sbom.SbomError) as cm:
            build(pins=pins)
        self.assertEqual(
            str(cm.exception),
            "gloop is shipped: remove it from 'bazel_dep' in "
            "tools/sbom/pins.json; fix: delete that bazel_dep entry; see "
            "tools/sbom/README.md")

    def test_shipped_pins_record_osv_coverage(self):
        for m, p in self.pins()["shipped"].items():
            self.assertIn(p["osv"], ("records", "no-records"), m)


class GitRoots(unittest.TestCase):
    """osv-scanner matches commits only through a git root (README.md)."""

    def test_writes_one_detached_git_root_per_component(self):
        doc = build()["shipped"]
        with tempfile.TemporaryDirectory() as out:
            roots = sbom.write_git_roots(doc, out)
            commits = [c for c in doc["components"]
                       if not c["purl"].startswith("pkg:deb/")]
            self.assertEqual(len(roots), len(commits))
            for c in commits:
                commit = [p["value"] for p in c["properties"]
                          if p["name"] == "dcfs:commit"][0]
                git = os.path.join(out, c["name"], ".git")
                self.assertEqual(open(os.path.join(git, "HEAD")).read(), commit + "\n")
                self.assertTrue(os.path.isdir(os.path.join(git, "objects")))
                self.assertTrue(os.path.isdir(os.path.join(git, "refs")))
                self.assertIn(c["externalReferences"][0]["url"],
                              open(os.path.join(git, "config")).read())

    def test_a_component_without_a_commit_fails(self):
        doc = {"components": [{"name": "x", "properties": []}]}
        with tempfile.TemporaryDirectory() as out:
            with self.assertRaisesRegex(sbom.SbomError, "x"):
                sbom.write_git_roots(doc, out)


class Fixture(unittest.TestCase):
    def test_seeded_fixture_is_a_deliberately_old_libfuse(self):
        # libfuse 3.2.0 predates the fix of CVE-2018-10906, which OSV holds
        # as a GIT range: the scanner self-check in ci.yml must find it.
        doc = json.loads(read("fixture"))
        self.assertEqual([(c["name"], c["purl"]) for c in doc["components"]],
                         [("libfuse", "pkg:github/libfuse/libfuse@cfdca8c6a0f901f409d0a66dd158bd6c8b470bb6")])
        props = {p["name"]: p["value"] for p in doc["components"][0]["properties"]}
        self.assertEqual(props["dcfs:commit"], "cfdca8c6a0f901f409d0a66dd158bd6c8b470bb6")


class VerifyCommits(unittest.TestCase):
    def fake(self, refs):
        return lambda repo, patterns: refs

    def pins(self):
        # Those of a release: a commit that no tag names is not asked for
        # (test_a_linked_archive_is_shipped_at_its_own_commit).
        return {name: pin
                for name, pin in json.loads(read("pins"))["shipped"].items()
                if "tag" in pin}

    def test_agreeing_commits_pass(self):
        pins = self.pins()
        def ls(repo, patterns):
            for p in pins.values():
                if p["repo"] == repo:
                    return f"{p['commit']}\trefs/tags/{p['tag']}\n"
        self.assertEqual(sbom.verify_commits(pins, ls), [])

    def test_annotated_tags_are_peeled(self):
        pins = self.pins()
        def ls(repo, patterns):
            for p in pins.values():
                if p["repo"] == repo:
                    return (f"{'0' * 40}\trefs/tags/{p['tag']}\n"
                            f"{p['commit']}\trefs/tags/{p['tag']}^{{}}\n")
        self.assertEqual(sbom.verify_commits(pins, ls), [])

    def test_a_moved_tag_is_reported(self):
        pins = self.pins()
        def ls(repo, patterns):
            for p in pins.values():
                if p["repo"] == repo:
                    return f"{'1' * 40}\trefs/tags/{p['tag']}\n"
        problems = sbom.verify_commits(pins, ls)
        self.assertEqual(len(problems), len(pins))
        self.assertIn("moved", problems[0])

    def test_a_missing_tag_is_reported(self):
        problems = sbom.verify_commits(self.pins(), lambda r, p: "")
        self.assertEqual(len(problems), len(self.pins()))
        self.assertIn("not found", problems[0])


TODAY = datetime.date(2026, 10, 6)


class Ignores(unittest.TestCase):
    def check(self, text):
        return sbom.check_ignores(text, TODAY)

    def test_valid(self):
        self.assertEqual(self.check(
            '[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = 2026-12-01\nreason = "no fix"\n'), [])

    def test_empty_config_is_fine(self):
        self.assertEqual(self.check("# nothing ignored\n"), [])

    def test_expired(self):
        p = self.check('[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = 2026-10-05\nreason = "r"\n')
        self.assertEqual(len(p), 1)
        self.assertIn("expired on 2026-10-05", p[0])

    def test_expires_today_is_still_valid(self):
        self.assertEqual(self.check('[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = 2026-10-06\nreason = "r"\n'), [])

    def test_missing_reason_and_date(self):
        p = self.check('[[IgnoredVulns]]\nid = "CVE-1"\n')
        self.assertEqual(len(p), 2)

    def test_blank_reason(self):
        p = self.check('[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = 2027-01-01\nreason = "  "\n')
        self.assertEqual(len(p), 1)

    def test_datetime_expiry(self):
        p = self.check('[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = 2026-10-05T00:00:00Z\nreason = "r"\n')
        self.assertIn("expired", p[0])

    def test_not_a_date(self):
        p = self.check('[[IgnoredVulns]]\nid = "CVE-1"\nignoreUntil = "soon"\nreason = "r"\n')
        self.assertIn("not a date", p[0])

    def test_committed_config_is_clean(self):
        self.assertEqual(sbom.check_ignores(read("config"), datetime.datetime.now(
            datetime.timezone.utc).date()), [])


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        if "=" in arg and not arg.startswith("-"):
            k, v = arg.split("=", 1)
            REPO[k] = v
    sys.argv = sys.argv[:1]
    unittest.main()
