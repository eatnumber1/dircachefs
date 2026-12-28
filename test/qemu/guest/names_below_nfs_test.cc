// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an NFS client sees of what it holds open below a name of SOURCE's root,
// once the name is covered: by a bind on the backing itself, by
// mountpoints= through dcfs. The client opens files and directories before,
// the server restarts with the name covered, and the client goes on by its
// handles. The same steps run on the backing alone and then through dcfs, and
// what was seen is compared. nfsd opens each handle in the kernel, by its own
// threads, and with subtree_check a file's handle carries its directory's too,
// which is then read for the file's name.
#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/dcfs_cthon04.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::Not;

struct Side {
  std::string_view tree;   // the directory of kSrc that is served
  std::string_view check;  // the export's subtree option
  bool through_dcfs = false;
};

std::string Outcome(const absl::Status &status) {
  return status.ok() ? "ok" : absl::StrCat("errno ", StatusToErrno(status));
}

class NamesBelowNfsTest : public DcfsCthon04Test {
 protected:
  static constexpr NfsVersion kVersion = NfsVersion::kV3;

  // Clients who are not root. nfsd asks for each of them whether they may
  // search the directories of a handle with subtree_check: those in kGroup may
  // search "mp".
  static constexpr gid_t kGroup = 2000;

  static absl::Status MakeTree(const std::string &top) {
    for (std::string_view dir :
         {"", "/mp", "/mp/sub", "/mp/sub/deep", "/out", "/cover"}) {
      RETURN_IF_ERROR(Mkdir(absl::StrCat(top, dir)));
    }
    for (std::string_view file :
         {"/mp/direct", "/mp/sub/x", "/mp/sub/y", "/mp/sub/deep/z", "/out/f"}) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(top, file), "old"));
    }
    constexpr mode_t kGroupSearches = 0750;
    std::string mp = absl::StrCat(top, "/mp");
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, mp, 0, kGroup, 0));
    return BackingFchmodat(DirFd::kCwd, mp, kGroupSearches, 0);
  }

  // Serves `side` to the client: with the name covered, or without.
  absl::Status Serve(const Side &side, bool covered) {
    std::string top = Outside(absl::StrCat(kSrc, "/", side.tree));
    std::string served = absl::StrCat(kSrc, "/", side.tree);
    if (side.through_dcfs) {
      served = std::string(kMnt);
      std::vector<std::string> flags;
      if (covered) flags.emplace_back("mountpoints=mp");
      ASSIGN_OR_RETURN(
          dcfs_, StartDcfsMount({.source = top,
                                 .mountpoint = Outside(kMnt),
                                 .cache_db = absl::StrCat("/cache/", side.tree),
                                 .flags = std::move(flags)}));
    }
    if (covered) {
      // As russ's machines do it: a directory of the disk's own over the name.
      std::string over = side.through_dcfs ? absl::StrCat(top, "/mp")
                                           : absl::StrCat(top, "/cover");
      RETURN_IF_ERROR(BackingMount(over.c_str(),
                                   absl::StrCat(Outside(served), "/mp"),
                                   nullptr, MS_BIND, nullptr));
    }
    RETURN_IF_ERROR(StartNfsdThreads(kVersion));
    return InDebian({"/usr/sbin/exportfs", "-o",
                     absl::StrCat("rw,no_root_squash,fsid=7,", side.check),
                     absl::StrCat("127.0.0.1:", served)});
  }
  absl::Status Unserve(const Side &side, bool covered) {
    RETURN_IF_ERROR(StopNfsd());
    std::string top = side.through_dcfs
                          ? Outside(kMnt)
                          : Outside(absl::StrCat(kSrc, "/", side.tree));
    if (covered) RETURN_IF_ERROR(BackingUmount2(absl::StrCat(top, "/mp"), 0));
    if (side.through_dcfs) RETURN_IF_ERROR(dcfs_->Unmount());
    dcfs_.reset();
    return absl::OkStatus();
  }

  // What a client sees of each held object, as lines.
  using Held = absl::btree_map<std::string, FileDescriptor>;
  static std::string ContentsOf(const FileDescriptor &fd, mode_t mode) {
    if (S_ISDIR(mode)) {
      absl::StatusOr<std::vector<std::string>> names =
          ListDirectory(ProcFdPath(fd));
      return absl::StrCat("lists ", names.ok() ? absl::StrJoin(*names, " ")
                                               : Outcome(names.status()));
    }
    absl::StatusOr<std::string> text = ReadFileToString(ProcFdPath(fd));
    return absl::StrCat("holds ", text.ok() ? *text : Outcome(text.status()));
  }
  static void Look(const Held &held, std::string_view when,
                   std::vector<std::string> &lines) {
    for (const auto &[name, fd] : held) {
      absl::StatusOr<struct stat> st = BackingFstat(fd);
      lines.push_back(absl::StrCat(
          when, ": ", name, ": ",
          st.ok() ? absl::StrCat("mode ", st->st_mode, " links ", st->st_nlink,
                                 " ", ContentsOf(fd, st->st_mode))
                  : Outcome(st.status())));
    }
  }
  // Look as `who`.
  static absl::Status LookAs(std::string_view who, const Identity &client,
                             const Held &held, std::string_view when,
                             std::vector<std::string> &lines) {
    ASSIGN_OR_RETURN(std::string seen,
                     InChild(
                         [&]() -> absl::StatusOr<std::string> {
                           std::vector<std::string> child;
                           Look(held, absl::StrCat(when, " as ", who), child);
                           return absl::StrJoin(child, "\n");
                         },
                         client));
    lines.push_back(std::move(seen));
    return absl::OkStatus();
  }
  // Look as a client who is not root and may search, then as root: the server
  // that has just started finds the way to what is held for the first.
  static absl::Status LookAsBoth(const Held &held, std::string_view when,
                                 std::vector<std::string> &lines) {
    RETURN_IF_ERROR(LookAs("a member",
                           {.uid = 1001, .gid = 1001, .groups = {kGroup}}, held,
                           when, lines));
    return LookAs("root", {.uid = 0, .gid = 0, .groups = {}}, held, when,
                  lines);
  }
  // Mounts the export of `side`, and opens what the client then holds.
  static absl::StatusOr<Held> MountAndHold(const Side &side) {
    // No attribute or name is kept by the client: each step asks the server.
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(NfsClientVersion::kV3,
                     absl::StrCat("127.0.0.1:",
                                  side.through_dcfs
                                      ? std::string(kMnt)
                                      : absl::StrCat(kSrc, "/", side.tree)),
                     kNfs, "actimeo=0,lookupcache=none"))));
    Held held;
    for (std::string_view name :
         {"mp/direct", "mp/sub", "mp/sub/x", "mp/sub/deep", "out"}) {
      ASSIGN_OR_RETURN(
          FileDescriptor fd,
          BackingOpenat(DirFd::kCwd, absl::StrCat(Outside(kNfs), "/", name),
                        O_RDONLY));
      held.emplace(name, std::move(fd));
    }
    return held;
  }
  // Changes what is below natively, in the backing's directory `raw`: in a
  // later tick than the last name made there. Until Linux 6.13 two changes in
  // one tick leave a directory one time, and the client, which has its names
  // by that time, does not ask again.
  static absl::Status ChangeNatively(const FileDescriptor &raw,
                                     std::string_view text, mode_t mode) {
    ASSIGN_OR_RETURN(struct stat sub, BackingFstatat(raw, "sub"));
    RETURN_IF_ERROR(WaitOutACoarseStamp(sub.st_mtim));
    for (std::string_view name : {"direct", "sub/x"}) {
      RETURN_IF_ERROR(
          WriteFile(absl::StrCat(ProcFdPath(raw), "/", name), text));
      RETURN_IF_ERROR(BackingFchmodat(raw, name, mode, 0));
    }
    return WriteFile(absl::StrCat(ProcFdPath(raw), "/sub/new", text.size()),
                     "n");
  }

  absl::StatusOr<std::vector<std::string>> Observe(const Side &side) {
    std::string top = Outside(absl::StrCat(kSrc, "/", side.tree));
    RETURN_IF_ERROR(MakeTree(top));
    // The backing's own directory, which the bind over it does not hide.
    ASSIGN_OR_RETURN(FileDescriptor raw,
                     BackingOpenat(DirFd::kCwd, absl::StrCat(top, "/mp"),
                                   O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(Serve(side, /*covered=*/false));
    ASSIGN_OR_RETURN(Held held, MountAndHold(side));
    // The server is new, and has nothing of them but what a handle says.
    RETURN_IF_ERROR(Unserve(side, /*covered=*/false));
    RETURN_IF_ERROR(DropCaches(top));
    RETURN_IF_ERROR(Serve(side, /*covered=*/true));

    std::vector<std::string> lines;
    auto note = [&](std::string_view what, const absl::Status &status) {
      lines.push_back(absl::StrCat(what, ": ", Outcome(status)));
    };
    RETURN_IF_ERROR(LookAsBoth(held, "covered", lines));
    RETURN_IF_ERROR(ChangeNatively(raw, "native", 0604));
    RETURN_IF_ERROR(LookAsBoth(held, "native", lines));
    RETURN_IF_ERROR(ChangeNatively(raw, "native again", 0664));
    RETURN_IF_ERROR(LookAsBoth(held, "native again", lines));
    const FileDescriptor &sub = held.at("mp/sub");
    const FileDescriptor &out = held.at("out");
    note("a file made below",
         WriteFile(absl::StrCat(ProcFdPath(sub), "/made"), "made"));
    note("a file moved below", BackingRenameat2(out, "f", sub, "f", 0));
    note("a file moved out", BackingRenameat2(sub, "y", out, "y", 0));
    note("a link made outside", BackingLinkat(sub, "x", out, "x", 0));
    note("a directory moved within",
         BackingRenameat2(sub, "deep", sub, "deeper", 0));
    note("a file removed below", BackingUnlinkat(sub, "made", 0));
    Look(held, "changed", lines);
    // Last: the client has what is refused to one for stale, for root too.
    size_t allowed = lines.size();
    RETURN_IF_ERROR(LookAs("a stranger",
                           {.uid = 1000, .gid = 1000, .groups = {}}, held,
                           "changed", lines));
    // The comparison has seen the handles work; and one refused, where nfsd
    // asks.
    for (size_t i = 0; i < allowed; ++i) {
      EXPECT_THAT(lines[i], Not(HasSubstr("errno")));
    }
    if (side.check == "subtree_check") {
      EXPECT_THAT(lines.back(), HasSubstr("mp/sub: errno"));
    }
    held.clear();
    RETURN_IF_ERROR(InDebian({"/bin/umount", std::string(kNfs)}));
    RETURN_IF_ERROR(raw.Close());
    RETURN_IF_ERROR(Unserve(side, /*covered=*/true));
    return lines;
  }
};

TEST_F(NamesBelowNfsTest, AClientsHandlesGoOnAsOnTheBacking) {
  ASSERT_THAT(EnterDebian(), IsOk());
  ASSERT_THAT(StartServer(kVersion), IsOk());
  ASSERT_THAT(StopNfsd(), IsOk());
  for (std::string_view check : {"no_subtree_check", "subtree_check"}) {
    SCOPED_TRACE(check);
    std::string plain = absl::StrCat("plain_", check);
    std::string served = absl::StrCat("served_", check);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> native,
                         Observe({.tree = plain, .check = check}));
    LOG(INFO) << check << ", on the backing:\n" << absl::StrJoin(native, "\n");
    ASSERT_OK_AND_ASSIGN(
        std::vector<std::string> through,
        Observe({.tree = served, .check = check, .through_dcfs = true}));
    EXPECT_THAT(through, ElementsAreArray(native));
  }
}

}  // namespace
}  // namespace dcfs
