"""Run in the lane, after rootfs_apply.py and dircachefs-53's wrapper commit:
python3 -I guest_apply.py SCRATCH"""
import os, re, shutil, sys
S = sys.argv[1]; sys.path.insert(0, S)
from bdeps import deps
P = 'test/qemu/'
for n in sorted(os.listdir(S + '/new/guest')):
    if n.endswith(('.cc', '.h')): shutil.copyfile(S + '/new/guest/' + n, P + n)
sp = {'third_party/debian/mkrootfs.h': '//third_party/debian:mkrootfs_lib'}
def dd(*f, own=()): return deps([P + x for x in f], set(own), 'test/qemu', sp)
f = P + 'BUILD.bazel'; b = open(f).read()
def cut(start, end, new):
    global b
    assert b.count(start) == 1, start
    i = b.index(start); j = b.index(end, i); b = b[:i] + new + b[j:]
def sub(a, n, count=1):
    global b
    assert b.count(a) == count, (a, b.count(a)); b = b.replace(a, n)
cut('py_binary(\n    name = "mkxfstests_rootfs"', '# The per-filesystem lists of tests that guest/xfstests.sh reads', '''cc_library(
    name = "guest_rootfs",
    testonly = 1,
    srcs = ["guest_rootfs.cc"],
    hdrs = ["guest_rootfs.h"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('guest_rootfs.cc', 'guest_rootfs.h', own=[':guest_rootfs']) + ''')

cc_binary(
    name = "mkguest_rootfs",
    testonly = 1,
    srcs = ["mkguest_rootfs_main.cc"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('mkguest_rootfs_main.cc') + ''')

cc_test(
    name = "guest_rootfs_test",
    size = "small",
    timeout = "short",
    srcs = ["guest_rootfs_test.cc"],
    data = [
        ":mkguest_rootfs",
        "//test/env:busybox",
    ],
    env = {
        "BUSYBOX": "$(rootpath //test/env:busybox)",
        "MKGUEST_ROOTFS": "$(rootpath :mkguest_rootfs)",
    },
    target_compatible_with = HOST_ONLY_COMPATIBLE,
''' + dd('guest_rootfs_test.cc') + ''')

cc_test(
    name = "install_dcfs_test",
    size = "small",
    timeout = "short",
    srcs = ["install_dcfs_test.cc"],
    data = [
        "guest/init",
        "//test/env:busybox",
    ],
    env = {
        "BUSYBOX": "$(rootpath //test/env:busybox)",
        "GUEST_INIT": "$(rootpath guest/init)",
    },
    target_compatible_with = HOST_ONLY_COMPATIBLE,
''' + dd('install_dcfs_test.cc') + ''')

''')
sub('# Named helper_* so that mkxfstests_rootfs.py stages it', '# Named helper_* so that mkguest_rootfs stages it')
sub('# The image is its contents plus --margin (mkxfstests_rootfs.py, image_bytes),', '# The image is its contents plus --margin (guest_rootfs.h, ImageBytes),')
sub('"$(location :mkxfstests_rootfs) --out $@ --margin 256M " +', '"$(location :mkguest_rootfs) --image xfstests --out $@ " +\n          "--margin 256M --debugfs $(location //test/env:debugfs) " +')
sub('"$(location :mkxfstests_rootfs) --image sqlite --out $@ " +\n          "--size 256M " +', '"$(location :mkguest_rootfs) --image sqlite --out $@ " +\n          "--margin 140M --debugfs $(location //test/env:debugfs) " +')
sub('        ":mkxfstests_rootfs",\n        "//third_party/e2fsprogs:mke2fs.conf",\n', '        ":mkguest_rootfs",\n        "//test/env:debugfs",\n        "//third_party/e2fsprogs:mke2fs.conf",\n', 2)
cut('# --size 256M: the contents fill 29285', 'genrule(\n    name = "sqlite_rootfs"', '''# --margin 140M: the contents were 120 MB on 2026-11-17, and 256 MB of image
# left the tests room enough.
''')
cut('# Self-check of the SQLite root file system image\n', '# ---- Guest tests in C++ ----', '''# What the SQLite image holds
# (docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, "The production
# path, end to end"): debugfs reads it without root.
cc_test(
    name = "sqlite_rootfs_test",
    size = "small",
    timeout = "short",
    srcs = ["sqlite_rootfs_test.cc"],
    data = [
        ":sqlite_rootfs",
        "//test/env:debugfs",
    ],
    env = {
        "DEBUGFS": "$(rootpath //test/env:debugfs)",
        "SQLITE_ROOTFS": "$(rootpath :sqlite_rootfs)",
    },
    target_compatible_with = HOST_ONLY_COMPATIBLE,
''' + dd('sqlite_rootfs_test.cc') + ''')

''')
open(f, 'w').write(b)
for n in ('scripts/mkxfstests_rootfs.py', 'mkxfstests_rootfs_image_test.py', 'sqlite_rootfs_test.py'): os.remove(P + n)
def rep(p, a, n):
    s = open(p).read(); assert s.count(a) == 1, (p, a, s.count(a)); open(p, 'w').write(s.replace(a, n))
rep('.github/workflows/ci.yml', 'mkxfstests_rootfs.py copies', 'mkguest_rootfs copies')
rep(P + 'README.md', '`mkxfstests_rootfs.py --margin`', '`mkguest_rootfs --margin`')
rep(P + 'guest/init', 'mkxfstests_rootfs.py): end', 'mkguest_rootfs): end')
rep(P + 'guest/sqlite_guest_test.cc', '(tcl_library of mkxfstests_rootfs.py)', '(guest_rootfs.h)')
rep(P + 'guest/xfstests.sh', 'test/qemu/scripts/mkxfstests_rootfs.py', 'test/qemu/guest_rootfs.h')
rep('third_party/xfstests/README.md', '`scripts/mkxfstests_rootfs.py`', '`mkguest_rootfs`')
rep('tools/test_needs_test.cc', '// mkxfstests_rootfs.py reads', '// mkguest_rootfs reads')
for p in ('tools/repo_shape_long_lines.txt', 'tools/repo_shape_python_files.txt', 'tools/repo_shape_shell_shebangs.txt'):
    s = open(p).read(); open(p, 'w').write(''.join(l for l in s.splitlines(True) if 'mkxfstests_rootfs' not in l and 'sqlite_rootfs_test' not in l))
