// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What programs and NFS clients see of a removal that a crash of the daemon cut
// short: what they see of one on the backing filesystem. The daemon dies after
// its unlinkat or renameat2 has changed the backing and before it has recorded
// that (phase 3), and starts again on the same boot, with a row for an object
// that is gone.
//
// The same steps run on the backing alone and then through dcfs, and what was
// seen is compared.
#include "test/qemu/guest/cut_removal.h"

#include <asm-generic/errno.h>
#include <fcntl.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::testing::ElementsAreArray;
using ::testing::HasSubstr;

absl::StatusOr<FileDescriptor> OpenToRead(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY);
}

class CutRemovalTest : public Cthon04Test {
 protected:
  static constexpr NfsVersion kVersion = NfsVersion::kV3;

  // Exports `dir`, by fsid as NfsServing.
  static absl::Status Export(std::string_view dir, int fsid) {
    return InDebian(
        {"/usr/sbin/exportfs", "-o",
         absl::StrCat("rw,fsid=", fsid, ",no_subtree_check,no_root_squash"),
         absl::StrCat("127.0.0.1:", dir)});
  }

  // One side of the comparison: the tree `name` below `mount` (kSrc or kMnt).
  // `cut` runs a removal and leaves the server down and the tree served anew.
  using Cut =
      absl::FunctionRef<absl::Status(const Removal &, const std::string &)>;
  absl::StatusOr<std::vector<std::string>> Observe(std::string_view mount,
                                                   int fsid,
                                                   std::string_view name,
                                                   Cut cut) {
    std::string root = Outside(mount);
    std::string dir = absl::StrCat(root, "/t/", name);
    std::string remote = absl::StrCat(Outside(kNfs), "/t/", name);
    RETURN_IF_ERROR(MakeTree(dir));
    RETURN_IF_ERROR(Export(mount, fsid));
    // An hour of cached attributes and names, so that the client asks for no
    // name again of its own accord.
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(NfsClientVersion::kV3, absl::StrCat("127.0.0.1:", mount),
                     kNfs, "actimeo=3600"))));

    absl::btree_map<std::string, absl::StatusOr<FileDescriptor>> held;
    for (std::string_view file : kFiles) {
      ASSIGN_OR_RETURN(FileDescriptor remote_fd,
                       OpenToRead(absl::StrCat(remote, "/", file)));
      held.emplace(file, std::move(remote_fd));
    }
    ASSIGN_OR_RETURN(Handles handles, HandlesOf(dir));

    std::vector<std::string> lines;
    auto look = [&](std::string_view when) -> absl::Status {
      auto add = [&](std::string_view how, std::string_view file,
                     std::string_view seen) {
        lines.push_back(absl::StrCat(when, ": ", how, " ", file, ": ", seen));
      };
      for (const auto &[file, fd] : held) add("NFS, open", file, Seen(fd));
      for (std::string_view file : kFiles) {
        add("NFS, name", file,
            Seen(OpenToRead(absl::StrCat(remote, "/", file))));
      }
      ASSIGN_OR_RETURN(std::vector<std::string> local,
                       LookAt(root, dir, handles));
      for (const std::string &line : local) {
        lines.push_back(absl::StrCat(when, ": here: ", line));
      }
      return absl::OkStatus();
    };

    RETURN_IF_ERROR(look("before"));
    for (const Removal &removal : kRemovals) {
      RETURN_IF_ERROR(cut(removal, dir)) << removal.what;
      RETURN_IF_ERROR(StartNfsdThreads(kVersion));
      RETURN_IF_ERROR(Export(mount, fsid));
      RETURN_IF_ERROR(look(removal.what));
      {
        ASSIGN_OR_RETURN(FileDescriptor fd, OpenToRead(dir));
        RETURN_IF_ERROR(BackingSyncfs(fd));
      }
      RETURN_IF_ERROR(look(absl::StrCat(removal.what, ", synced")));
      // The filesystem may give it the gone one's number.
      RETURN_IF_ERROR(
          WriteFile(absl::StrCat(dir, "/again", lines.size()), "another file"));
      RETURN_IF_ERROR(look(absl::StrCat(removal.what, ", number free")));
    }
    held.clear();
    RETURN_IF_ERROR(InDebian({"/bin/umount", std::string(kNfs)}));
    RETURN_IF_ERROR(StopNfsd());
    return lines;
  }

  // Runs `removal` in `dir` of the dcfs mount, kills the daemon once the
  // backing has changed, and starts it again.
  absl::Status CrashInRemoval(const Removal &removal, const std::string &dir) {
    ASSIGN_OR_RETURN(
        HeldRemoval held,
        HeldRemoval::Start(*dcfs_, removal, dir,
                           absl::StrCat(Outside(kSrc), "/t/served")));
    RETURN_IF_ERROR(held.Crash(*dcfs_));
    RETURN_IF_ERROR(StopNfsd());
    RETURN_IF_ERROR(StartDcfs());
    ASSIGN_OR_RETURN(std::string log, dcfs_->Log());
    // The start had the row of what is gone, whose handle says ESTALE, or that
    // it has no link left while the server still had the file open. (On ext4
    // without a journal those of the removals before are there too.)
    bool found = absl::StrContains(log, "rows whose handles answer ESTALE") ||
                 absl::StrContains(log, "forgot 1 rows of objects removed");
    RET_CHECK(found || !removal.goes) << log;
    return absl::OkStatus();
  }
};

TEST_F(CutRemovalTest, EveryoneSeesWhatTheBackingShows) {
  ASSERT_THAT(EnterDebian(), IsOk());
  ASSERT_THAT(StartServer(kVersion), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                       Observe(kSrc, 1, "plain",
                               [&](const Removal &removal,
                                   const std::string &dir) -> absl::Status {
                                 RETURN_IF_ERROR(removal.Run(dir));
                                 return StopNfsd();
                               }));
  LOG(INFO) << "on the backing:\n" << absl::StrJoin(native, "\n");
  ASSERT_THAT(StartDcfs(), IsOk());
  ASSERT_THAT(StartNfsdThreads(kVersion), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::vector<std::string> served,
      Observe(kMnt, 2, "served",
              [&](const Removal &removal, const std::string &dir) {
                return CrashInRemoval(removal, dir);
              }));
  EXPECT_THAT(served, ElementsAreArray(native));
  // The comparison has seen a handle of a gone file refused.
  EXPECT_THAT(absl::StrJoin(native, "\n"),
              HasSubstr(absl::StrCat(
                  "rmdir: here: handle of gone: open: errno ", ESTALE)));
  ASSERT_THAT(dcfs_->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
