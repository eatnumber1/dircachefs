"""Run in the lane: python3 -I diffcov_apply.py SCRATCH"""
import os, re, shutil, sys, glob
S = sys.argv[1]; sys.path.insert(0, S)
import bdeps
P = 'tools/diff_coverage/'
for n in os.listdir(S + '/new/diffcov'): shutil.copyfile(S + '/new/diffcov/' + n, P + n)
X = {'tools/script_test.h': '//tools:script_test', 'tools/process_runner.h': '//tools:process_runner', 'tools/command_runner.h': '//tools:command_runner', 'tools/unchanged_lines.h': '//tools:unchanged_lines_lib'}
def dd(*f, own=()): return bdeps.deps([P + x for x in f], set(own), 'tools/diff_coverage', X)
b = open(P + 'BUILD.bazel').read()
i = b.index('load("@rules_python'); j = b.index('load("//test/qemu:manual_tests.bzl"')
b = b[:i] + 'load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library", "cc_test")\nload("//test/qemu:host_only.bzl", "HOST_ONLY_CC_COMPATIBLE")\n' + b[j:]
b = b.replace('load("//tools:tree_files.bzl"', 'load("//tools:style_checks.bzl", "style_findings_here")\nload("//tools:tree_files.bzl"')
i = b.index('# The diff-coverage check ('); j = b.index('# Every test of the package: a root')
b = b[:i] + '''cc_library(
    name = "diff_coverage",
    testonly = True,
    srcs = ["diff_coverage.cc"],
    hdrs = ["diff_coverage.h"],
''' + dd('diff_coverage.cc', 'diff_coverage.h', own=[':diff_coverage']) + ''')

cc_binary(
    name = "check",
    testonly = True,
    srcs = ["check_main.cc"],
    data = ["//tools:unchanged_lines"],
    env = {"UNCHANGED_LINES": "$(rootpath //tools:unchanged_lines)"},
    visibility = ["//tools:__pkg__"],
''' + dd('check_main.cc') + ''')

cc_test(
    name = "diff_coverage_test",
    size = "small",
    timeout = "short",
    srcs = ["diff_coverage_test.cc"],
    data = ["//:docs/coverage.md"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('diff_coverage_test.cc') + ''')

cc_test(
    name = "check_test",
    size = "small",
    timeout = "short",
    srcs = ["check_test.cc"],
    data = [
        ":check",
        "//:.github/workflows/ci.yml",
        "//tools:unchanged_lines",
    ],
    env = {
        "CHECK": "$(rootpath :check)",
        "UNCHANGED_LINES": "$(rootpath //tools:unchanged_lines)",
        "WORKFLOW": "$(rootpath //:.github/workflows/ci.yml)",
        # git reads no configuration but this, commits as nobody, and starts no
        # maintenance in the background, which could outlive the test.
        "GIT_CONFIG_GLOBAL": "/dev/null",
        "GIT_CONFIG_NOSYSTEM": "1",
        "GIT_AUTHOR_NAME": "Test",
        "GIT_AUTHOR_EMAIL": "t@example.com",
        "GIT_COMMITTER_NAME": "Test",
        "GIT_COMMITTER_EMAIL": "t@example.com",
        "GIT_CONFIG_COUNT": "2",
        "GIT_CONFIG_KEY_0": "maintenance.auto",
        "GIT_CONFIG_VALUE_0": "false",
        "GIT_CONFIG_KEY_1": "gc.auto",
        "GIT_CONFIG_VALUE_1": "0",
    },
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('check_test.cc') + ''')

# Every C++ source of this package, for //tools:approved_macros_test (the
# scan of macro definitions); tools/repo_shape.py checks that no package
# with C++ lacks this group.
filegroup(
    name = "all_cxx_sources",
    srcs = glob([
        "**/*.cc",
        "**/*.h",
    ]),
    visibility = ["//tools:__pkg__"],
)

''' + b[j:].rstrip('\n') + '\n\nstyle_findings_here()\n'
open(P + 'BUILD.bazel', 'w').write(b)
for f in glob.glob(P + '*.py') + glob.glob(P + 'testdata/*') + ['tools/ci_diff_coverage_test.py', 'tools/coverage_diff.py', 'tools/coverage_diff_test.py']: os.remove(f)
f = 'tools/BUILD.bazel'; s = open(f).read()
for n in ('ci_diff_coverage_test', 'coverage_diff_lib', 'coverage_diff', 'coverage_diff_test'):
    s, k = re.subn(r'\n(#[^\n]*\n)*py_\w+\(\n    name = "%s",\n.*?\n\)\n' % n, '\n', s, count=1, flags=re.S); print(n, k)
s = s.replace('        "$(rootpaths //tools/dedup:style_findings)",\n', '        "$(rootpaths //tools/dedup:style_findings)",\n        "$(rootpaths //tools/diff_coverage:style_findings)",\n')
s = s.replace('        "//tools/dedup:style_findings",\n', '        "//tools/dedup:style_findings",\n        "//tools/diff_coverage:style_findings",\n')
s = s.replace('        "$(locations //tools/dedup:all_cxx_sources)",\n', '        "$(locations //tools/dedup:all_cxx_sources)",\n        "$(locations //tools/diff_coverage:all_cxx_sources)",\n')
s = s.replace('        "//tools/dedup:all_cxx_sources",\n', '        "//tools/dedup:all_cxx_sources",\n        "//tools/diff_coverage:all_cxx_sources",\n')
open(f, 'w').write(s)
for f in ('tools/repo_shape_python_files.txt', 'tools/repo_shape_long_lines.txt', 'tools/cache_trust_allow.txt'):
    t = open(f).read().splitlines(True)
    open(f, 'w').write(''.join(l for l in t if not re.search(r'tools/diff_coverage[:/]|coverage_diff|ci_diff_coverage', l)))
print('by hand: docs (testing.md, coverage.md, tools/agents/README.md, test/qemu/README.md, mechanized), visibilities')
