"""Run in the lane: python3 -I spec_apply.py SCRATCH"""
import os, shutil, sys
S = sys.argv[1]; sys.path.insert(0, S)
import bdeps; bdeps.FIX['pugixml.hpp'] = '@pugixml'
P = 'formal/spec_check/'
for n in sorted(os.listdir(S + '/new/spec')): shutil.copyfile(S + '/new/spec/' + n, P + n)
def dd(*f, own=()): return bdeps.deps([P + x for x in f], set(own), 'formal/spec_check', {'tools/script_test.h': '//tools:script_test'})
def lib(name, c): return '# %s\ncc_library(\n    name = "%s",\n    testonly = True,\n    srcs = ["%s.cc"],\n    hdrs = ["%s.h"],\n    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,\n%s)\n\n' % (c, name, name, name, dd(name + '.cc', name + '.h', own=[':' + name]))
f = P + 'BUILD.bazel'; b = open(f).read()
i = b.index('# The checks: constants every'); j = b.index('# The known-bad and known-good modules')
b = b[:i] + lib('model', "SANY's tree of a specification, and its configurations.") + lib('frame', 'The analysis of the frames of actions.') + lib('spec_check', 'The checks.') + lib('tlc_runs', "The TLC runs of the model, by Bazel's query.") + b[j:]
i = b.index('# Self-check (test/qemu/README.md'); j = b.index('# Every test of the package: a root')
b = b[:i] + '''cc_test(
    name = "spec_check_test",
    size = "small",
    timeout = "moderate",
    srcs = ["spec_check_test.cc"],
    data = [
        ":testdata",
        "//third_party/tlaplus:sany_dump",
    ],
    env = {"SANY_DUMP": "$(rootpath //third_party/tlaplus:sany_dump)"},
    target_compatible_with = HOST_ONLY_COMPATIBLE,
''' + dd('spec_check_test.cc') + ''')

# The model's own TLC runs (//formal:tlc_runs_query) pass the checks.
cc_test(
    name = "model_specs_test",
    size = "medium",
    timeout = "eternal",
    srcs = ["model_specs_test.cc"],
    data = [
        "//formal:model_files",
        "//formal:tlc_runs_query",
        "//third_party/tlaplus:sany_dump",
    ],
    env = {
        "SANY_DUMP": "$(rootpath //third_party/tlaplus:sany_dump)",
        "TLC_RUNS_QUERY": "$(rootpath //formal:tlc_runs_query)",
    },
    target_compatible_with = HOST_ONLY_COMPATIBLE,
''' + dd('model_specs_test.cc') + ''')

''' + b[j:]
b = b.replace('# Mechanical checks of the TLA+ model: see\n# spec_check.py. Each runs', '# Mechanical checks of the TLA+ model: see\n# spec_check.h. Each runs')
b = b.replace('load("@rules_python//python:py_library.bzl", "py_library")\nload("@rules_python//python:py_test.bzl", "py_test")\n', 'load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")\n').replace('"HOST_ONLY_COMPATIBLE")', '"HOST_ONLY_CC_COMPATIBLE", "HOST_ONLY_COMPATIBLE")', 1)
open(f, 'w').write(b)
for n in ('spec_check.py', 'spec_check_self_check_test.py', 'spec_check_test.py'): os.remove(P + n)
def rep(p, a, n, c=1):
    s = open(p).read(); assert s.count(a) == c, (p, a, s.count(a)); open(p, 'w').write(s.replace(a, n))
rep('MODULE.bazel', 'bazel_dep(name = "simdjson", version = "5.3.0")\n', 'bazel_dep(name = "simdjson", version = "5.3.0")\nbazel_dep(name = "pugixml", version = "1.16")\n')
Q = {'spec_check_self_check_test': 'SELF', '//formal/spec_check:spec_check_test': '//formal/spec_check:model_specs_test'}
for p in ('formal/BUILD.bazel', 'formal/README.md', 'test/qemu/README.md', 'third_party/tlaplus/tlc.bzl', 'tools/BUILD.bazel', 'tools/ci_test_weights.h'):
    s = open(p).read()
    s = s.replace('spec_check:spec_check_test', 'spec_check:model_specs_test').replace('spec_check:spec_check_self_check_test', 'spec_check:spec_check_test')
    open(p, 'w').write(s)
p = 'tools/repo_shape_python_files.txt'
s = open(p).read(); open(p, 'w').write(''.join(l for l in s.splitlines(True) if 'formal/spec_check' not in l))

# The module chain, the code operators and the subsumed runs, from
# formal/dcfs_modules_test.py.
f = P + 'BUILD.bazel'; b = open(f).read()
b = b.replace('# The checks.\ncc_library(', lib('subsumed_runs', 'The checks of the configurations against each other.') + '# The checks.\ncc_library(')
j = b.index('# Every test of the package: a root')
b = b[:j] + '''cc_test(
    name = "subsumed_runs_test",
    size = "small",
    timeout = "short",
    srcs = ["subsumed_runs_test.cc"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('subsumed_runs_test.cc') + ''')

cc_test(
    name = "module_chain_test",
    size = "small",
    timeout = "short",
    srcs = ["module_chain_test.cc"],
    data = ["//formal:dcfs_modules"],
    env = {"CHAIN": "$(rootpaths //formal:dcfs_modules)"},
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('module_chain_test.cc') + ''')

cc_test(
    name = "code_operators_test",
    size = "small",
    timeout = "short",
    srcs = ["code_operators_test.cc"],
    data = [
        "//bedrock:all_cxx_sources",
        "//dcfs:all_cxx_sources",
        "//formal:model_files",
        "//fusewire:all_cxx_sources",
        "//tools:model_code_ops_unnamed.txt",
    ],
    env = {
        "MODEL_FILES": "$(rootpaths //formal:model_files)",
        "SOURCES": "$(rootpaths //dcfs:all_cxx_sources) $(rootpaths //bedrock:all_cxx_sources) $(rootpaths //fusewire:all_cxx_sources)",
        "UNNAMED": "$(rootpath //tools:model_code_ops_unnamed.txt)",
    },
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('code_operators_test.cc') + ''')

''' + b[j:]
open(f, 'w').write(b)
import re
p = 'formal/BUILD.bazel'; s = open(p).read()
i = s.index('genquery(\n    name = "dcfs_consumers_query"'); j = s.index('load(\n    "//test/qemu:manual_tests.bzl"', i)
s = s[:i] + s[j:]
a = "# The model's sources: the MC roots plus the chain."
assert a in s
s = s.replace(a, '''# The chain in its order, for the rules and tests elsewhere that need it.
filegroup(
    name = "dcfs_modules",
    srcs = DCFS_MODULES,
    visibility = [
        "//formal/spec_check:__pkg__",
        "//tools/mutation:__pkg__",
    ],
)

''' + a)
open(p, 'w').write(s)
p = 'formal/trace.bzl'; s = open(p).read()
s, n = re.subn(r'# The ten-module chain of formal/dcfs.tla.\nDCFS_TLA_FILES = \[\n.*?\n\]\n\n', '', s, flags=re.S); assert n == 1
assert s.count('default = DCFS_TLA_FILES') == 2
s = s.replace('default = DCFS_TLA_FILES', 'default = ["//formal:dcfs_modules"]')
open(p, 'w').write(s)
p = 'tools/mutation/BUILD.bazel'; s = open(p).read()
s, n = re.subn(r'# The ten-module chain of formal/dcfs.tla, parsed by tla_operators_test.\nDCFS_MODULES = \[\n.*?\n\]\n\n', '', s, flags=re.S); assert n == 1
rl = [('SCOPE_MODULES = DCFS_MODULES + [\n', 'SCOPE_MODULES = [\n    "//formal:dcfs_modules",\n', 1),
      ('"dcfs=" + ",".join(["$(rootpath %s)" % m for m in DCFS_MODULES])', '"\\"dcfs=$(rootpaths //formal:dcfs_modules)\\""', 1),
      ('        "testdata/snippets.tla",\n    ] + DCFS_MODULES,', '        "testdata/snippets.tla",\n        "//formal:dcfs_modules",\n    ],', 1),
      ('"modules=" + ",".join(["$(rootpath %s)" % m for m in SCOPE_MODULES])', '"\\"modules=" + " ".join(["$(rootpaths %s)" % m for m in SCOPE_MODULES]) + "\\""', 2)]
for a, n, c in rl: assert s.count(a) == c, a; s = s.replace(a, n)
open(p, 'w').write(s)
rep('tools/mutation/tla_operators_test.py', 'ARGS["dcfs"].split(",")', 'ARGS["dcfs"].split()')
rep('tools/mutation/mutate_tla_test.py', 'ARGS["modules"].split(",")', 'ARGS["modules"].split()')
j = 'third_party/tlaplus/sany/SanyDump.java'
rep(j, '    return config;\n', '    // Not checked for a deadlock: CHECK_DEADLOCK FALSE.\n    if (!model.getCheckDeadlock()) {\n      add(doc, config, "check_deadlock", "FALSE", "");\n    }\n    return config;\n')
for n in ('formal/dcfs_modules_test.py', 'formal/tlc_measured.tsv', 'tools/subsumed_tlc_known.txt'): os.remove(n)
print('by hand: tools/BUILD.bazel (exports, test list), ci_test_weights.h, README and MC.tla mentions, unnamed list header, python_files list')
