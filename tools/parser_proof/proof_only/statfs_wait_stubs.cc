// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a STATFS that waits (harness_readlink.cc,
// with FILESYSTEM), beside readlink_stubs.cc: the source's mount, and the
// system call. The number of blocks stands for all that it says.
#include <sys/statvfs.h>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/readlink_ghost.h"

namespace dcfs {
namespace {

// Any number, which no other descriptor here has.
constexpr int kMount = 7;
int g_mount = kMount;

// What failed, with an errno that the harness is told.
absl::Status Failed() {
  absl::Status failed = AnyErrno();
  g_link.error = StatusToErrno(failed);
  return failed;
}

}  // namespace

// It stands for a member.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
absl::StatusOr<const FileDescriptor *absl_nonnull> MountFds::Get() const {
  if (LinkFails("no-mount")) return Failed();
  return reinterpret_cast<const FileDescriptor *>(&g_mount);
}

}  // namespace dcfs

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
absl::StatusOr<struct statvfs> SizeOfSource(
    const bedrock::FileDescriptor
        &fd) __asm__("_ZN7bedrock8syscalls8fstatvfsERKNS_14FileDescriptorE");
absl::StatusOr<struct statvfs> SizeOfSource(const bedrock::FileDescriptor &fd) {
  using dcfs::Check;
  using dcfs::g_link;
  Check(*reinterpret_cast<const int *>(&fd) == dcfs::g_mount,
        "other-descriptor");
  Check(g_link.in_wait, "called-outside-the-wait");
  if (dcfs::LinkFails("fstatvfs")) return dcfs::Failed();
  ++g_link.reads;
  g_link.told = true;
  g_link.answer = g_link.target;
  struct statvfs size = {};
  size.f_blocks = static_cast<unsigned char>(g_link.target);
  return size;
}
// NOLINTEND(misc-use-internal-linkage)
