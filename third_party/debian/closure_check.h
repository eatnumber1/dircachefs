// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Checks that a Debian tree's programs find every library inside the tree.
//
// The glibc loader, given --library-path, still falls back to the machine's
// own /lib, /usr/lib and ld.so.cache when a library is not in the path: a
// library missing from the tree is then taken from the host silently, and
// mixed with the tree's own libc it crashes at best (F1338 S0, M1).
// `ld.so --list` prints where each library resolves without running the
// program; any that resolves outside the tree, or is not found, is a problem.
#ifndef DCFS_THIRD_PARTY_DEBIAN_CLOSURE_CHECK_H_
#define DCFS_THIRD_PARTY_DEBIAN_CLOSURE_CHECK_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs::debian {

// The tree-relative paths of the libraries `program` (a path in `tree`) needs
// that resolve inside the tree. `extra_dirs` are tree directories searched
// after the loader's usual two (see Problems).
absl::StatusOr<std::vector<std::string>> Libraries(
    std::string_view tree, std::string_view program,
    const std::vector<std::string> &extra_dirs = {});

// What is wrong with the closure of `program`, one line each; empty if
// nothing. A static program has none. `extra_dirs` are the directories a
// program's absolute RUNPATH names in its package (usr/lib/x86_64-linux-gnu/
// ceph for fio): a guest finds them at the same path, a host-run wrapper does
// not.
absl::StatusOr<std::vector<std::string>> Problems(
    std::string_view tree, std::string_view program,
    const std::vector<std::string> &extra_dirs = {});

// The ELF programs in usr/bin and usr/sbin of the tree, as tree-relative
// paths, sorted.
absl::StatusOr<std::vector<std::string>> ElfPrograms(std::string_view tree);

// The shared objects a program loads with dlopen, which `ld.so --list` of the
// program does not show and which the host's ld.so.cache can serve a library
// of: QEMU's modules, perl's XS modules, NSS and gconv modules. `spec` is a
// tree directory (every .so below it) or `directory@prefix` (the .so files
// of that directory only, named with the prefix). Tree-relative paths.
absl::StatusOr<std::vector<std::string>> SharedObjects(std::string_view tree,
                                                       std::string_view spec);

// Whether the ELF file at `path` has a PT_INTERP or PT_DYNAMIC segment: a
// program or a shared object, not a static program.
absl::StatusOr<bool> NeedsLoader(std::string_view path);

}  // namespace dcfs::debian

#endif  // DCFS_THIRD_PARTY_DEBIAN_CLOSURE_CHECK_H_
