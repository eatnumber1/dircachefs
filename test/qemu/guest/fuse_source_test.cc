// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs refuses a SOURCE on a FUSE filesystem before it asks that filesystem's
// server for anything by ioctl. The server is fusewire/testonly/raw_fuse.h;
// dcfs is its libraries in this process.
#include <fcntl.h>
#include <linux/fuse.h>

#include <cerrno>
#include <memory>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/own_request.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// A FUSE filesystem has no UUID, which the kernel says without its server
// (fs/ioctl.c:ioctl_getfsuuid, Linux v6.18), and the start's probe identifies
// SOURCE before it asks for the root's generation (FS_IOC_GETVERSION). So no
// such server has a say in what the daemon, which is root, is answered.
// No proof: none was tried, because whom the kernel asks is the kernel's.
TEST(FuseSourceTest, AFuseSourceIsRefusedAndItsServerIsNotAsked) {
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<RawFuse> fuse,
      RawFuse::Mount("refused_source", {.export_support = true}));
  fuse->OnNext(FUSE_IOCTL, [&](const RequestHeader &header) {
    fuse->Send(header.unique, EncodeIoctl(-ENOTTY, ""));
    return true;
  });
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Connection db,
      sqlite3::ConnectionFactory{
          .path = absl::StrCat(::testing::TempDir(), "/source.db")}
          .Open());
  MountFds mounts;
  absl::BitGen rng = SeededBitGen();
  Context ctx{.db = db, .mounts = mounts, .rng = rng};
  OwnRequest request;
  absl::Status probed = fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor source,
                     BackingOpenat(DirFd::Cwd(), fuse->mountpoint(),
                                   O_RDONLY | O_DIRECTORY));
    return ProbeRoot(ctx, request, source).status();
  });
  EXPECT_THAT(probed, StatusIs(absl::StatusCode::kUnimplemented,
                               HasSubstr("gives no filesystem UUID")));
  EXPECT_TRUE(fuse->ActIsDue()) << "the server was asked by ioctl";
}

}  // namespace
}  // namespace dcfs
