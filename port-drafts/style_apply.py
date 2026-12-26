# in the lane, after macros_apply.py: install the style checks
import os,re,shutil,subprocess,sys
S=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,S)
import bdeps
def rd(p): return open(p).read()
def wr(p,t): open(p,'w').write(t)
P='tools/style'; os.makedirs(P,exist_ok=True)
for f in os.listdir(f'{S}/new/style'): shutil.copy(f'{S}/new/style/{f}',P)
for f in os.listdir(f'{S}/new/style_tools'): shutil.copy(f'{S}/new/style_tools/{f}','tools/')
SP={'tools/approved_macros.h':'//tools:approved_macros_list','bedrock/syscalls.h':'//bedrock:syscalls'}
def d(files,own=()):
    x=bdeps.deps([f'{P}/{f}' for f in files],set(own),P,SP)
    if 'googletest//:gtest_main' in x: x=x.replace('        "@googletest//:gtest_main",','        "@googletest//:gtest",\n        "@googletest//:gtest_main",')
    return x
LIBS=['allowlist','cxx_text','fixtures','function_listing','query_files','rule_fixes','sanitizer_flags','scoped_check','suppressions','test_arguments','tidy_output','verdict','canned_diagnostics']
TESTS=['allowlist','cxx_text','fixtures','function_listing','query_files','sanitizer_flags','scoped_check','suppressions','tidy_output','verdict']
OUT={'allowlist':'','approved':''}
b='''# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The style checks over our C++: what reads the outputs of the style lint
# (//tools:style_checks.bzl) and holds them against the lists of the findings
# we know of. //tools:style_checks_test judges the whole tree with it.
load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_CC_COMPATIBLE")
load("//test/qemu:manual_tests.bzl", "manual_guest_tests_suite")
load("//tools:style_checks.bzl", "style_findings_here")
load("//tools:tree_files.bzl", "tree_files")

tree_files()

# A target of this package includes only headers of its direct deps
# (layering_check).
package(features = ["layering_check"])

'''
VIS={'fixtures','query_files','rule_fixes','test_arguments','tidy_output','verdict'}
for l in LIBS:
    b+=f'cc_library(\n    name = "{l}",\n    testonly = True,\n    srcs = ["{l}.cc"],\n    hdrs = ["{l}.h"],\n'
    if l in VIS: b+='    visibility = ["//tools:__pkg__"],\n'
    b+=d([l+'.cc',l+'.h'],[':'+l])+')\n\n'
b+='''# `bazel run //tools:style_check -- <files or targets>` (style_check_main.cc).
cc_binary(
    name = "style_check",
    testonly = True,
    srcs = ["style_check_main.cc"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
    visibility = ["//tools:__pkg__"],
'''+d(['style_check_main.cc'])+''')

# Makes //tools/style_matchers:tidy_config.
cc_binary(
    name = "tidy_config_maker",
    testonly = True,
    srcs = ["tidy_config_main.cc"],
    visibility = ["//tools/style_matchers:__pkg__"],
'''+d(['tidy_config_main.cc'])+''')

'''
for t in TESTS:
    b+=f'cc_test(\n    name = "{t}_test",\n    size = "small",\n    timeout = "short",\n    srcs = ["{t}_test.cc"],\n'
    if t=='sanitizer_flags': b+='''    data = [
        "//:.bazelrc",
        "//test/qemu:sanitized.bzl",
        "//test/qemu:unsanitized.bzl",
        "//tools:style_checks.bzl",
    ],
    env = {
        "BAZELRC": "$(rootpath //:.bazelrc)",
        "SANITIZED_BZL": "$(rootpath //test/qemu:sanitized.bzl)",
        "STYLE_BZL": "$(rootpath //tools:style_checks.bzl)",
        "UNSANITIZED_BZL": "$(rootpath //test/qemu:unsanitized.bzl)",
    },
'''
    b+='    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,\n'+d([t+'_test.cc'])+')\n\n'
b+='manual_guest_tests_suite()\n\nstyle_findings_here()\n'
wr(P+'/BUILD.bazel',b)
# tools/BUILD.bazel
t=rd('tools/BUILD.bazel')
def rule(name,start=None):
    m=re.search(r'\n(?:#[^\n]*\n)*\w+\(\n    name = "%s",\n'%re.escape(name),t); e=t.index('\n)\n',m.end())+3
    return m.start()+1,e
def cut(name):
    global t
    a,e=rule(name); t=t[:a]+t[e:].lstrip('\n')
def dt(f):
    x=bdeps.deps(['tools/'+f],set(),'tools',SP); return x
a,e=rule('style_checks_test'); r=t[a:e]
r=r.replace('py_test(','cc_test(').replace('srcs = ["style_checks_test.py"]','srcs = ["style_checks_test.cc"]').replace('    main = "style_checks_test.py",\n','')
r=r.replace('        "allowlist=$(rootpath style_checks_allow.txt)",\n        "thin_allowlist=$(rootpath thin_syscall_twin_sites.txt)",\n        "walk_allowlist=$(rootpath unordered_walk_sites.txt)",\n        "raw_names=$(rootpath raw_syscalls_names.txt)",\n','        "$(rootpath style_checks_allow.txt)",\n        "$(rootpath thin_syscall_twin_sites.txt)",\n        "$(rootpath unordered_walk_sites.txt)",\n        "$(rootpath raw_syscalls_names.txt)",\n')
r=r.replace('"macros=$(','"$(').replace('"tidy_config=$(','"$(')
r=r.replace('        "$(rootpaths //tools/sbom:style_findings)",\n','        "$(rootpaths //tools/sbom:style_findings)",\n        "$(rootpaths //tools/style:style_findings)",\n').replace('        "//tools/sbom:style_findings",\n','        "//tools/sbom:style_findings",\n        "//tools/style:style_findings",\n')
r=re.sub(r'    deps = \[":style_checks_lib"\],\n',lambda m:dt('style_checks_test.cc'),r)
r=r.replace('= HOST_ONLY_COMPATIBLE','= HOST_ONLY_CC_COMPATIBLE')
t=t[:a]+r+t[e:]
a,e=rule('style_matchers_test'); r=t[a:e]
r=r.replace('py_test(','cc_test(').replace('srcs = ["style_matchers_test.py"]','srcs = ["style_matchers_test.cc"]').replace('    main = "style_matchers_test.py",\n','')
r=r.replace('        "macros=$(rootpath approved_macros.txt)",\n','        "$(rootpath approved_macros.txt)",\n        "$(rootpath raw_syscalls_names.txt)",\n        "$(rootpath //:.clang-tidy)",\n')
r=r.replace('    data = [\n        "approved_macros.txt",\n','    data = [\n        "approved_macros.txt",\n        "raw_syscalls_names.txt",\n        "//:.clang-tidy",\n')
r=re.sub(r'    deps = \[":style_checks_lib"\],\n',lambda m:dt('style_matchers_test.cc'),r).replace('= HOST_ONLY_COMPATIBLE','= HOST_ONLY_CC_COMPATIBLE')
t=t[:a]+r+t[e:]
for n in ('style_checks_lib','style_check_lib','style_check_test','style_checks_self_check_test','style_fix_lib','style_fix','style_fix_test','approved_macros_lib'):
    if f'name = "{n}"' in t: cut(n)
a,e=rule('style_check')
t=t[:a]+'''# `bazel run //tools:style_check -- <files or targets>`: clang-tidy and the
# matchers (its custom checks) on the named translation units only, through
# the same aspect, lists and .clang-tidy as :style_checks_test, so a file
# that passes here passes the repo-wide test.
alias(
    name = "style_check",
    testonly = True,
    actual = "//tools/style:style_check",
)
'''+t[e:]
t=t.replace('''        # style_findings_last reads style_checks.OURS, the paths it judges.
        ":style_checks_lib",
''','')
wr('tools/BUILD.bazel',t)
# matchers
f='tools/style_matchers/BUILD.bazel'; t=rd(f)
t=t.replace('''# `tools/style_check.py gen-config` at build time and never checked in, so it
# cannot be stale.''','''# //tools/style:tidy_config_maker at build time and never checked in, so it
# cannot be stale.''')
t=t.replace('''    name = "tidy_config",
    srcs''','''    name = "tidy_config",
    testonly = True,
    srcs''').replace('''    cmd = "$(location //tools:style_check) gen-config $@ " +
          "$(location //:.clang-tidy) $(locations :matchers) " +
          "$(location //tools:raw_syscalls_names.txt)",
    tools = ["//tools:style_check"],''','''    cmd = "$(location //tools/style:tidy_config_maker) $@ " +
          "$(location //:.clang-tidy) " +
          "$(location //tools:raw_syscalls_names.txt) $(locations :matchers)",
    tools = ["//tools/style:tidy_config_maker"],''')
t=t.replace("# style_checks.py's scanner assumes (forms/forms.query).","# tools/style/query_files.h assumes (forms/forms.query).")
wr(f,t)
# the aspect: no flags files
f='tools/style_checks.bzl'; t=rd(f)
t=t.replace('''
        # The flags, one per line, for tools/style_fix.py: the same list the
        # tidy action takes, so a fix runs under the build's own flags.
        flags_file = ctx.actions.declare_file(stem + ".flags.txt")
        ctx.actions.write(flags_file, "\\n".join(flags_of_source) + "\\n")
        outputs.append(flags_file)
''','')
t=t.replace('into the configuration (tools/style_checks.py, gen_config)','into the configuration (//tools/style:tidy_config_maker)')
t=t.replace('//tools:style_checks.py reads it (see its docstring)','//tools/style:tidy_output reads it')
t=t.replace('a file it cannot parse (style_checks.py tells','a file it cannot parse (tools/style/tidy_output.h tells')
t=t.replace('for tools/style_check.py:','for //tools:style_check:').replace('tools/style_checks_test.py fails','//tools:style_checks_test fails')
wr(f,t)
# repo_shape: the judged paths from .clang-tidy, which style_matchers_test holds equal to kOurPaths
f='tools/repo_shape.py'; t=rd(f)
t=t.replace('import style_checks  # noqa: E402\n','')
t=t.replace('node.func.id == "py_test"):\n            continue\n        keywords = {k.arg: k.value for k in node.keywords}\n        name = keywords.get("name")\n        if not (isinstance(name, ast.Constant) and\n                name.value == STYLE_TEST_TARGET)','node.func.id == "cc_test"):\n            continue\n        keywords = {k.arg: k.value for k in node.keywords}\n        name = keywords.get("name")\n        if not (isinstance(name, ast.Constant) and\n                name.value == STYLE_TEST_TARGET)')
t=t.replace('"or has no py_test of that name)','"or has no cc_test of that name)').replace('there. The test itself reads its args (style_checks_test.py)."""','there. The test itself reads its args (style_checks_test.cc)."""')
t=t.replace('def style_findings_last(root, tracked=None, ours=style_checks.OURS):','''def style_judged_paths(root):
    """The paths whose findings //tools:style_checks_test judges: the header
    filter of .clang-tidy, which //tools:style_matchers_test holds equal to
    kOurPaths of tools/style/tidy_output.h."""
    text = read(root, ".clang-tidy")
    return re.compile(re.search(r"^HeaderFilterRegex: '(.*)'$", text,
                                re.MULTILINE).group(1))


def style_findings_last(root, tracked=None, ours=None):''')
t=t.replace('''    tracked = tracked_files(root, tracked)
    exempt = unmodified_copies(root)
    declaring = cc_declaring_defs(root, tracked)
    listed = {}
    for line in read(root, *STYLE_UNCOVERED_LIST)''','''    tracked = tracked_files(root, tracked)
    ours = ours or style_judged_paths(root)
    exempt = unmodified_copies(root)
    declaring = cc_declaring_defs(root, tracked)
    listed = {}
    for line in read(root, *STYLE_UNCOVERED_LIST)''')
t=t.replace('"widen OURS (tools/style_checks.py, the matchers, "','"widen kOurPaths (tools/style/tidy_output.h, the matchers, "').replace('style_checks.OURS','kOurPaths')
wr(f,t)
f='tools/repo_shape_self_check_test.py'; t=rd(f)
t=t.replace("""'py_test(\\n    name = "style_checks_test",""","""'cc_test(\\n    name = "style_checks_test",""").replace("""'py_test(name = "style_checks_test",""","""'cc_test(name = "style_checks_test",""").replace('style_checks.OURS','kOurPaths')
wr(f,t)
def lines(p,drop,add=()):
    l=[x for x in rd(p).splitlines(True) if not any(d in x for d in drop)]; wr(p,''.join(l))
gone=['tools/style_check.py','tools/style_check_test.py','tools/style_checks.py','tools/style_checks_self_check_test.py','tools/style_checks_test.py','tools/style_matchers_test.py','tools/style_fix.py','tools/style_fix_test.py','tools/approved_macros.py']
for g in gone:
    if os.path.exists(g): os.remove(g)
l=rd('tools/repo_shape_python_files.txt').splitlines(True)
wr('tools/repo_shape_python_files.txt',''.join(x for x in l if x.strip() not in gone+['//tools:style_fix','//tools:style_fix_lib','//tools:style_check','//tools:style_check_lib','//tools:style_checks_lib','//tools:approved_macros_lib']))
lines('tools/repo_shape_long_lines.txt',['tools/style_fix.py'])
lines('tools/tree_wide_tests.txt',['//tools:style_checks_self_check_test |'])
for lab in ['//bedrock:status','//bedrock:syscalls','//bedrock:subprocess','//bedrock:environment','//bedrock:span_of','//bedrock/testonly:files','//bedrock/testonly:assert_ok_and_assign','//tools:process_runner','//tools:script_test','//tools:approved_macros_list']:
    print(lab, subprocess.run(['python3','-I',S+'/vis.py','//'+P,lab],capture_output=True,text=True).stdout.strip())
print(subprocess.run(['git','grep','-n','style_checks\\.py\\|style_check\\.py\\|style_fix\\|style_checks_self_check\\|style_check_test\\|style_checks\\.OURS\\|flags\\.txt\\|style_checks_lib','--',':!docs/plan'],capture_output=True,text=True).stdout)
