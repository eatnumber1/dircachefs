// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The config.h SnapRAID v15.2's ./configure writes on x86-64 Linux with glibc,
// written by hand: the checks of configure.ac answered for the guest's one
// target, and the version `autover.sh` reads from git (the archive has no
// .git, so it would answer "0"). third_party/snapraid/README.md has the
// reasoning and the rule for changing it.
#ifndef THIRD_PARTY_SNAPRAID_CONFIG_H_
#define THIRD_PARTY_SNAPRAID_CONFIG_H_

#define PACKAGE "snapraid"
#define PACKAGE_NAME "SnapRAID CLI"
#define PACKAGE_TARNAME "snapraid"
#define PACKAGE_URL "https://www.snapraid.it"
#define PACKAGE_BUGREPORT ""
#define PACKAGE_VERSION "15.2"
#define PACKAGE_STRING "SnapRAID CLI 15.2"
#define VERSION "15.2"

// AM_CPPFLAGS' -DSYSCONFDIR="${sysconfdir}" with the default prefix /usr/local.
#define SYSCONFDIR "/usr/local/etc"

// AC_USE_SYSTEM_EXTENSIONS and AC_SYS_LARGEFILE.
#define _GNU_SOURCE 1
#define _FILE_OFFSET_BITS 64

// AC_CHECK_HEADERS.
#define HAVE_DIRENT_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_UNISTD_H 1
#define HAVE_MATH_H 1
#define HAVE_EXECINFO_H 1
#define HAVE_STRINGS_H 1
#define HAVE_GETOPT_H 1
#define HAVE_SYSLOG_H 1
#define HAVE_GRP_H 1
#define HAVE_PWD_H 1
#define HAVE_ALLOCA_H 1
#define HAVE_SYS_WAIT_H 1
#define HAVE_SYS_FILE_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_SYSMACROS_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_PRCTL_H 1
#define HAVE_SYS_SYSINFO_H 1
#define HAVE_SYS_UTSNAME_H 1
#define HAVE_SYS_VFS_H 1
#define HAVE_SYS_STATFS_H 1
#define HAVE_LINUX_FS_H 1
#define HAVE_LINUX_BTRFS_H 1
#define HAVE_LINUX_FIEMAP_H 1
#define HAVE_LINUX_CLOSE_RANGE_H 1
#define HAVE_PTHREAD_H 1
#define HAVE_CLOSE_RANGE_CLOEXEC 1

// AC_CHECK_FUNCS.
#define HAVE_CLOSE_RANGE 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GETOPT 1
#define HAVE_GETOPT_LONG 1
#define HAVE_SNPRINTF 1
#define HAVE_VSNPRINTF 1
#define HAVE_SIGACTION 1
#define HAVE_FTRUNCATE 1
#define HAVE_FALLOCATE 1
#define HAVE_FSYNC 1
#define HAVE_POSIX_FADVISE 1
#define HAVE_SYNC_FILE_RANGE 1
#define HAVE_SYNCFS 1
#define HAVE_FUTIMES 1
#define HAVE_FUTIMENS 1
#define HAVE_FUTIMESAT 1
#define HAVE_LOCALTIME_R 1
#define HAVE_LUTIMES 1
#define HAVE_UTIMENSAT 1
#define HAVE_FSTATAT 1
#define HAVE_FLOCK 1
#define HAVE_RENAMEAT 1
#define HAVE_STATX 1
#define HAVE_BACKTRACE 1
#define HAVE_BACKTRACE_SYMBOLS 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_FEXECVE 1
#define HAVE_PIPE2 1
#define HAVE_EACCESS 1
#define HAVE_FACCESSAT 1
#define HAVE_STATFS 1

// AC_CHECK_MEMBERS and AC_STRUCT_DIRENT_*.
#define HAVE_STRUCT_DIRENT_D_INO 1
#define HAVE_STRUCT_DIRENT_D_TYPE 1
#define HAVE_STRUCT_STAT_ST_NLINK 1
#define HAVE_STRUCT_STAT_ST_MTIM_TV_NSEC 1
#define HAVE_STRUCT_STATFS_F_TYPE 1

// AX_PTHREAD, and --enable-asm (the default).
#define HAVE_PTHREAD 1
#define HAVE_ASSEMBLY 1

#endif  // THIRD_PARTY_SNAPRAID_CONFIG_H_
