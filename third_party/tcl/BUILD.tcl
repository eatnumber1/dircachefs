# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# BUILD file for @tcl (see MODULE.bazel's http_archive and
# third_party/tcl/README.md): Tcl 8.6.18 as a static library and a tclsh, built
# for SQLite's test fixture (third_party/sqlite_src). The autoconf build is not
# used. The compile definitions are those a configure run on Linux with glibc
# wrote (third_party/tcl/sources.bzl); threads are on (SQLite's thread tests need
# them), shared-library loading is off (tclLoadNone.c: nothing is loaded in the
# guest), and zlib is Tcl's own copy in compat/zlib, not the host's.

load("@dircachefs//third_party/tcl:sources.bzl", "TCL_DEFS", "TCL_SRCS", "ZLIB_SRCS")
load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library")

# unix/Makefile.in's tclUuid.h rule, from the tarball's manifest.uuid.
genrule(
    name = "tcl_uuid_h",
    testonly = 1,
    srcs = ["manifest.uuid"],
    outs = ["unix/tclUuid.h"],
    cmd = "(echo '#define TCL_VERSION_UUID \\'; cat $<; echo) > $@",
)

# Static glibc loads its NSS modules with dlopen at run time, which dies with
# SIGSEGV in this static tclsh (gdb: getpwuid_r from TclpGetPwUid at startup,
# for tcl_platform(user)). The passwd and group lookups answer "no such entry"
# through the linker's --wrap (the same device dcfs's fault builds use); the
# SQLite tests look up no user or group.
genrule(
    name = "nss_shim_c",
    testonly = 1,
    outs = ["nss_shim.c"],
    cmd = """cat > $@ <<'EOF'
#include <grp.h>
#include <pwd.h>
#include <stddef.h>
#include <sys/types.h>

int __wrap_getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t len,
                      struct passwd **result) {
  *result = NULL;
  return 0;
}

struct passwd *__wrap_getpwuid(uid_t uid) { return NULL; }

struct passwd *__wrap_getpwnam(const char *name) { return NULL; }

struct group *__wrap_getgrgid(gid_t gid) { return NULL; }

struct group *__wrap_getgrnam(const char *name) { return NULL; }

int __wrap_getpwnam_r(const char *name, struct passwd *pwd, char *buf,
                      size_t len, struct passwd **result) {
  *result = NULL;
  return 0;
}

int __wrap_getgrgid_r(gid_t gid, struct group *grp, char *buf, size_t len,
                      struct group **result) {
  *result = NULL;
  return 0;
}

int __wrap_getgrnam_r(const char *name, struct group *grp, char *buf,
                      size_t len, struct group **result) {
  *result = NULL;
  return 0;
}
EOF
""",
)

# The same sanitizer opt-out as pjdfstest and xfstests: a separate process in
# the guest, never linked into dcfs.
_NO_SAN = select({
    "@bedrock//tools/build_settings:asan_build": ["-fno-sanitize=address"],
    "@bedrock//tools/build_settings:ubsan_build": ["-fno-sanitize=undefined"],
    "//conditions:default": [],
})

_STATIC = select({
    "@bedrock//tools/build_settings:asan_build": [],
    "@bedrock//tools/build_settings:ubsan_build": [],
    "//conditions:default": ["fully_static_link"],
})

cc_library(
    name = "tcl",
    testonly = 1,
    srcs = TCL_SRCS + ZLIB_SRCS + [
        ":nss_shim_c",
        ":tcl_uuid_h",
    ] + glob([
        "generic/*.h",
        "libtommath/*.h",
        "unix/*.h",
        "compat/zlib/*.h",
    ]),
    hdrs = ["generic/tcl.h"],
    copts = TCL_DEFS + [
        "-DBUILD_tcl",
        # unix/Makefile.in's TCL_LOCATIONS: the default script library and
        # package path compiled into tclUnixInit.c. The tests and the guest set
        # TCL_LIBRARY, which wins at run time; escaped quotes survive Bazel's
        # shell-style splitting of a copt.
        "-DTCL_LIBRARY=\\\"/usr/lib/tcl8.6\\\"",
        "-DTCL_PACKAGE_PATH=\\\"/usr/lib\\\"",
        # tclPkgConfig.c reports these paths from `info`/`tcl::pkgconfig`.
        "-DCFG_RUNTIME_BINDIR=\\\"/usr/bin\\\"",
        "-DCFG_RUNTIME_DEMODIR=\\\"/usr/share/doc/tcl8.6/demos\\\"",
        "-DCFG_RUNTIME_DOCDIR=\\\"/usr/share/doc/tcl8.6\\\"",
        "-DCFG_RUNTIME_INCDIR=\\\"/usr/include/tcl8.6\\\"",
        "-DCFG_RUNTIME_LIBDIR=\\\"/usr/lib\\\"",
        "-DCFG_RUNTIME_SCRDIR=\\\"/usr/lib/tcl8.6\\\"",
        "-DCFG_INSTALL_BINDIR=\\\"/usr/bin\\\"",
        "-DCFG_INSTALL_DEMODIR=\\\"/usr/share/doc/tcl8.6/demos\\\"",
        "-DCFG_INSTALL_DOCDIR=\\\"/usr/share/doc/tcl8.6\\\"",
        "-DCFG_INSTALL_INCDIR=\\\"/usr/include/tcl8.6\\\"",
        "-DCFG_INSTALL_LIBDIR=\\\"/usr/lib\\\"",
        "-DCFG_INSTALL_SCRDIR=\\\"/usr/lib/tcl8.6\\\"",
        "-DSTATIC_BUILD=1",
        "-DHAVE_ZLIB=1",
        "-DNDEBUG=1",
        "-DMP_FIXED_CUTOFFS",
        "-DMP_NO_STDINT",
        "-DTCL_CFG_OPTIMIZED=1",
        # Bazel splits a copt like a shell: the escaped quotes keep the string.
        "-DPACKAGE_VERSION=\\\"8.6\\\"",
        # Third-party upstream code: not held to this project's -Werror.
        "-w",
    ] + _NO_SAN,
    # Directories of the repository, not of the execution root, so an
    # includes attribute and not -I copts.
    includes = [
        "compat/zlib",
        "generic",
        "libtommath",
        "unix",
    ],
    linkopts = [
        "-lpthread",
        "-lm",
        "-Wl,--wrap=getpwuid_r",
        "-Wl,--wrap=getpwnam_r",
        "-Wl,--wrap=getpwuid",
        "-Wl,--wrap=getpwnam",
        "-Wl,--wrap=getgrgid",
        "-Wl,--wrap=getgrnam",
        "-Wl,--wrap=getgrgid_r",
        "-Wl,--wrap=getgrnam_r",
    ],
    linkstatic = True,
    # .c files that other .c files include (regcomp.c, regexec.c, tclUtf.c):
    # textual, compiled only as part of their includer.
    textual_hdrs = [
        "generic/rege_dfa.c",
        "generic/regc_color.c",
        "generic/regc_cvec.c",
        "generic/regc_lex.c",
        "generic/regc_locale.c",
        "generic/regc_nfa.c",
        "generic/tclUniData.c",
    ] + glob(["generic/*.decls"]),  # included by the *StubInit.c files
    visibility = ["//visibility:public"],
    # The --wrap'd getpwuid_r and the rest are defined by nss_shim.c in this
    # library. In a sanitizer build (dynamic glibc) the archive member that
    # defines them was not pulled in, they stayed undefined weak symbols, and
    # TclpGetPwUid called address 0 at startup (SEGV pc 0 in
    # sqlite_guest_test under ASan); every member is linked.
    alwayslink = True,
)

cc_binary(
    name = "tclsh",
    testonly = 1,
    srcs = ["unix/tclAppInit.c"],
    copts = ["-w"] + _NO_SAN,
    features = _STATIC,
    linkstatic = True,
    visibility = ["//visibility:public"],
    deps = [":tcl"],
)

# Tcl's script library (init.tcl and the rest). A static tclsh finds it
# through TCL_LIBRARY, the directory of init.tcl.
filegroup(
    name = "library",
    testonly = 1,
    srcs = glob(["library/**"]),
    visibility = ["//visibility:public"],
)

exports_files(
    [
        "library/init.tcl",
        "manifest.uuid",
        "unix/Makefile.in",
    ],
    visibility = ["//visibility:public"],
)
