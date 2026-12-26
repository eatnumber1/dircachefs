"""Puts the image builder's drafts into the lane: python3 -I rootfs_apply.py SCRATCH"""
import os, re, sys
S = sys.argv[1]; sys.path.insert(0, S)
from bdeps import deps
D = S + '/new/rootfs/'; P = 'third_party/debian/'
names = sorted(os.listdir(D))
BED = 'backing_syscalls fd span_of status subprocess'.split()
for n in names:
    t = open(D + n).read()
    for b in BED: t = t.replace('"dcfs/%s.h"' % b, '"bedrock/%s.h"' % b).replace('(dcfs/%s.h' % b, '(bedrock/%s.h' % b)
    L = t.split('\n'); i = 0
    while i < len(L):
        if L[i].startswith('#include "'):
            j = i
            while j < len(L) and L[j].startswith('#include "'): j += 1
            L[i:j] = sorted(L[i:j]); i = j
        else: i += 1
    open(P + n, 'w').write('\n'.join(L))
sp = {'third_party/debian/mkrootfs.h': ':mkrootfs_lib'}
def dd(*f, own=()): return deps([P + x for x in f], set(own), 'third_party/debian', sp)
def lib(name, stem, comment):
    return '# %s\ncc_library(\n    name = "%s",\n    testonly = True,\n    srcs = ["%s.cc"],\n    hdrs = ["%s.h"],\n%s)\n\n' % (
        comment, name, stem, stem, dd(stem + '.cc', stem + '.h', own=[':' + name]))
f = P + 'BUILD.bazel'; b = open(f).read()
def cut(start, end, new):
    global b
    assert b.count(start) == 1, start
    i = b.index(start); j = b.index(end, i); b = b[:i] + new + b[j:]
cut('py_binary(\n    name = "mkrootfs"', 'genrule(\n    name = "rootfs",',
  'cc_binary(\n    name = "mkrootfs",\n    testonly = True,\n    srcs = ["mkrootfs_main.cc"],\n' + dd('mkrootfs_main.cc') + ')\n\n'
  + lib('mkrootfs_lib', 'mkrootfs', 'What mkrootfs does (mkrootfs.h).')
  + lib('rootfs_tree', 'rootfs_tree', 'The files of an image, before there is one.')
  + lib('tar_entries', 'tar_entries', 'Reads and writes tar files.')
  + lib('image_inodes', 'image_inodes', 'What an image holds, as debugfs says.'))
b = b.replace('genrule(\n    name = "rootfs",\n', 'genrule(\n    name = "rootfs",\n    testonly = True,\n')
cut('# Test first: before scripts/mkrootfs.py existed', '# The packages of each set are those checked in', '''# The builder on small tars, with the real tools.
cc_test(
    name = "mkrootfs_test",
    size = "small",
    timeout = "short",
    srcs = ["mkrootfs_test.cc"],
    data = [
        ":mkrootfs",
        "//test/env:debugfs",
        "//test/env:mke2fs",
        "//test/env:qemu_img",
        "//third_party/e2fsprogs:mke2fs.conf",
    ],
    env = {
        "DEBUGFS": "$(rootpath //test/env:debugfs)",
        "MKE2FS": "$(rootpath //test/env:mke2fs)",
        "MKE2FS_CONF": "$(rootpath //third_party/e2fsprogs:mke2fs.conf)",
        "MKROOTFS": "$(rootpath :mkrootfs)",
        "QEMU_IMG": "$(rootpath //test/env:qemu_img)",
    },
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('mkrootfs_test.cc') + ''')

cc_test(
    name = "tar_entries_test",
    size = "small",
    timeout = "short",
    srcs = ["tar_entries_test.cc"],
    data = ["//test/env:busybox"],
    env = {"BUSYBOX": "$(rootpath //test/env:busybox)"},
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('tar_entries_test.cc') + ''')

''')
cut('py_test(\n    name = "rootfs_invariant_test"', '# F1338: Debian trixie host tools', '''cc_test(
    name = "rootfs_invariant_test",
    size = "medium",
    srcs = ["rootfs_invariant_test.cc"],
    data = [
        ":rootfs",
        "//test/env:debugfs",
        "@debian//:flat",
    ],
    env = {
        "DEBUGFS": "$(rootpath //test/env:debugfs)",
        "IMAGE": "$(rootpath :rootfs)",
        "TAR": "$(rootpath @debian//:flat)",
    },
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
''' + dd('rootfs_invariant_test.cc') + ''')

''' + lib('rootfs_expectation', 'rootfs_expectation', 'What the headers of a tar say of the image made from it.')
+ '''cc_test(
    name = "rootfs_expectation_test",
    size = "small",
    timeout = "short",
    srcs = ["rootfs_expectation_test.cc"],
''' + dd('rootfs_expectation_test.cc') + ''')

''')
b = b.replace('scripts/mkrootfs.py', 'mkrootfs').replace('mkrootfs.py', 'mkrootfs')
for k in ('py_binary', 'py_library', 'py_test'):
    if not re.search(r'^\s*(%s\(|for .*%s)' % (k, k), b, re.M):
        b = b.replace('load("@rules_python//python:%s.bzl", "%s")\n' % (k, k), '')
if not re.search(r'= HOST_ONLY_COMPATIBLE', b): b = b.replace('"HOST_ONLY_CC_COMPATIBLE", "HOST_ONLY_COMPATIBLE"', '"HOST_ONLY_CC_COMPATIBLE"')
open(f, 'w').write(b)
c = open('tools/carried_copies.txt').read().split('\n')
rows = [P + n + ' | ours | - | - | -' for n in names]
i = next(i for i, l in enumerate(c) if l.startswith(P)); j = i
while c[j].startswith(P): j += 1
c[i:j] = sorted(c[i:j] + rows); open('tools/carried_copies.txt', 'w').write('\n'.join(c))
