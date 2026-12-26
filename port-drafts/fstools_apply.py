"""Run in the lane: installs the fstools port. usage: fstools_apply.py SCRATCH"""
import os, re, shutil, sys
S=sys.argv[1]
for f in ('fstools_archive.h','fstools_archive.cc','fstools_archive_test.cc','mkfstools_main.cc'):
    shutil.copyfile(S+'/new/fstools/'+f,'test/qemu/'+f)
p='test/qemu/BUILD.bazel'
s=open(p).read()
a=s.index('# Step 26.17: the mkfs part of the initramfs of a test whose disks are in the\n')
b=s.index('# The declared busybox with a directory of applet links as the whole PATH, for\n')
new='''# Step 26.17: the mkfs part of the initramfs of a test whose disks are in the
# guest's RAM (qemu_test's `ram_disks`).
cc_library(
    name = "fstools_archive",
    testonly = 1,
    srcs = ["fstools_archive.cc"],
    hdrs = ["fstools_archive.h"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
    deps = [
        ":cpio_newc",
        "//bedrock:span_of",
        "//bedrock:status",
        "//bedrock/testonly:files",
        "@absl//absl/container:btree",
        "@absl//absl/status",
        "@absl//absl/status:status_macros",
        "@absl//absl/status:statusor",
        "@absl//absl/strings",
    ],
)

cc_binary(
    name = "mkfstools",
    testonly = 1,
    srcs = ["mkfstools_main.cc"],
    target_compatible_with = HOST_ONLY_CC_COMPATIBLE,
    deps = [
        ":fstools_archive",
        "//bedrock:span_of",
        "//bedrock/testonly:files",
        "@absl//absl/base:nullability",
        "@absl//absl/status",
        "@absl//absl/status:status_macros",
        "@absl//absl/status:statusor",
        "@absl//absl/strings:str_format",
    ],
)

cc_test(
    name = "fstools_archive_test",
    size = "small",
    timeout = "short",
    srcs = ["fstools_archive_test.cc"],
    data = [":mkfstools"],
    env = {"MKFSTOOLS": "$(rootpath :mkfstools)"},
    target_compatible_with = HOST_ONLY_COMPATIBLE,
    deps = [
        ":cpio_newc",
        ":fstools_archive",
        "//bedrock:span_of",
        "//bedrock:syscalls",
        "//bedrock/testonly:assert_ok_and_assign",
        "//tools:script_test",
        "@absl//absl/status",
        "@absl//absl/status:status_matchers",
        "@absl//absl/strings",
        "@googletest//:gtest_main",
    ],
)

genrule(
    name = "fstools_cpio",
    testonly = 1,
    srcs = [
        "//third_party/e2fsprogs:mke2fs.conf",
        "//test/env:fstools_root",
    ],
    outs = ["fstools.cpio.gz"],
    cmd = " ".join([
        "$(location :mkfstools)",
        "$(location //test/env:fstools_root)",
        "$(location //third_party/e2fsprogs:mke2fs.conf)",
        "/dev/stdout | gzip -n -1 >$@",
    ]),
    tools = [":mkfstools"],
    visibility = ["//visibility:public"],
)

'''
s=s[:a]+new+s[b:]
open(p,'w').write(s)
for f in ('test/qemu/scripts/mkfstools.py','test/qemu/scripts/mkfstools_test.py'): os.remove(f)
p='tools/repo_shape_python_files.txt'
s=open(p).read(); s=''.join(l for l in s.splitlines(True) if 'mkfstools' not in l); open(p,'w').write(s)
for f in ('test/qemu/README.md','test/qemu/guest/ramdisk_lib.sh'):
    s=open(f).read(); assert s.count('scripts/mkfstools.py')==1; open(f,'w').write(s.replace('scripts/mkfstools.py','fstools_archive.h'))
