// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts: what a make of a name that fails looks like through nfsd and
// through overlayfs, which make it inside the kernel on a FUSE file system of
// dcfs's timeouts (test/qemu/guest/raw_fuse.h; no dcfs). Neither asks for the
// name again as open(2), mknod(2) and symlink(2) do after an ESTALE
// (kernel_facts_fuse_cache_test).
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_BIND)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "fusewire/fuse_wire.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/kernel_release.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/raw_fuse.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

constexpr mode_t kPrivateMode = 0600;

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

absl::Status Look(const std::string &path) {
  return BackingStatx(DirFd::kCwd, path, 0, STATX_INO).status();
}

absl::Status CreateFile(const std::string &path) {
  return BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY, kPrivateMode)
      .status();
}

// The requests since `from` that look for the name `name` or make it. A make
// is a MKNOD, but for nfsd's NFSv4 a CREATE from Linux 7.0 on
// (64a989dbd144, fs/namei.c:dentry_create).
std::string AskedOf(const RawFuse &fuse, size_t from, std::string_view name) {
  std::vector<std::string> asked;
  for (const DecodedRequest &request : fuse.Decoded(from)) {
    if (const auto *lookup = std::get_if<LookupRequest>(&request.body)) {
      if (lookup->name == name) asked.emplace_back("look");
    } else if (const auto *mknod = std::get_if<MknodRequest>(&request.body)) {
      if (mknod->name == name) asked.emplace_back("make");
    } else if (const auto *create = std::get_if<CreateRequest>(&request.body)) {
      if (create->name == name) asked.emplace_back("make");
    }
  }
  return absl::StrJoin(asked, " ");
}

// PF_KTHREAD, include/linux/sched.h.
constexpr uint64_t kPfKthread = 0x00200000;

// The flags of thread `pid`: field 9 of its stat file, counted from the end of
// its name.
absl::StatusOr<uint64_t> ThreadFlags(uint32_t pid) {
  ASSIGN_OR_RETURN(std::string stat,
                   ReadFileToString(absl::StrCat("/proc/", pid, "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(std::string_view(stat).substr(stat.rfind(')') + 1), ' ',
                     absl::SkipEmpty());
  constexpr size_t kFlagsAfterName = 9 - 3;
  uint64_t flags = 0;
  if (fields.size() <= kFlagsAfterName ||
      !absl::SimpleAtoi(fields[kFlagsAfterName], &flags)) {
    return InternalErrorBuilder() << "unexpected stat file: " << stat;
  }
  return flags;
}

// What a program sees of `name` in `dir`, below which `fuse` is: absent; then
// made by a create that `fuse` answers with `error`, though it has the name
// from then on; then looked for, created and looked for again. Each but the
// last with the requests that it made of `fuse` (whether the last asks is a
// matter of what nfsd still keeps).
std::vector<std::string> FailedCreate(RawFuse &fuse, const std::string &dir,
                                      const std::string &name, int error) {
  std::string path = absl::StrCat(dir, "/", name);
  std::vector<std::string> seen;
  auto step = [&](std::string_view what,
                  absl::FunctionRef<absl::Status()> call) {
    size_t before = fuse.LogSize();
    absl::Status status = fuse.Serve([&] { return call(); });
    seen.push_back(absl::StrCat(what, " ", Outcome(status), " [",
                                AskedOf(fuse, before, name), "]"));
  };
  step("stat", [&] { return Look(path); });
  fuse.OnNext({FUSE_MKNOD, FUSE_CREATE}, [&](const RequestHeader &header) {
    absl::StatusOr<uint64_t> flags = ThreadFlags(header.pid);
    if (flags.ok()) {
      seen.emplace_back((*flags & kPfKthread) != 0 ? "by a kernel thread"
                                                   : "by a program's thread");
    } else {
      seen.push_back(flags.status().ToString());
    }
    fuse.ReuseNode(kOtherFile, /*generation=*/1, name, header.nodeid);
    fuse.Fail(header.unique, error == ESTALE ? ReplyError::Of<ESTALE>()
                                             : ReplyError::Of<EIO>());
    return true;
  });
  step("create", [&] { return CreateFile(path); });
  step("stat", [&] { return Look(path); });
  step("create", [&] { return CreateFile(path); });
  seen.push_back(
      absl::StrCat("stat ", Outcome(fuse.Serve([&] { return Look(path); }))));
  return seen;
}

// Overlayfs makes the file inside the create(2) of the program's thread. The
// repeat that ESTALE gives the program (kernel_facts_fuse_cache_test) makes the
// name again without a LOOKUP before it, so the program gets EEXIST in place
// of the error. Overlayfs keeps the name as absent either way.
TEST(FuseUnderOverlayFactsTest, AFailedCreateIsMadeAgainWithNoLookup) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("under_overlay", {.dcfs_policy = true}));
  std::string lower = absl::StrCat(TestTmp(), "/lower");
  std::string merged = absl::StrCat(TestTmp(), "/merged");
  ASSERT_THAT(Mkdir(lower), IsOk());
  ASSERT_THAT(Mkdir(merged), IsOk());
  std::string options =
      absl::StrCat("lowerdir=", lower, ",upperdir=", fuse->In("upper"),
                   ",workdir=", fuse->In("work"));
  absl::Status mounted = fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(Mkdir(fuse->In("upper")));
    RETURN_IF_ERROR(Mkdir(fuse->In("work")));
    return BackingMount("overlay", merged, "overlay", 0, options.c_str());
  });
  ASSERT_THAT(mounted, IsOk());
  EXPECT_THAT(FailedCreate(*fuse, merged, "stale", ESTALE),
              ElementsAre("stat ENOENT [look]", "by a program's thread",
                          "create EEXIST [look make make]", "stat ENOENT []",
                          "create ESTALE [look]", "stat ENOENT"));
  EXPECT_THAT(FailedCreate(*fuse, merged, "io", EIO),
              ElementsAre("stat ENOENT [look]", "by a program's thread",
                          "create EIO [look make]", "stat ENOENT []",
                          "create EEXIST [make]", "stat ENOENT"));
  EXPECT_THAT(fuse->Serve([&] { return BackingUmount2(merged, 0); }), IsOk());
}

// nfsd makes the file on a thread of its own. An ESTALE has the client repeat
// the create, which then finds the name: the program is told of success, or of
// EEXIST by NFSv4 before Linux 7.0, and never of an error. Any other error
// reaches the program once. The name then stays absent for the clients until a
// create asks for it.
TEST(FuseUnderNfsdFactsTest, AFailedCreateLeavesTheNameAbsentForClients) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<NfsStack> stack, NfsStack::Start());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("under_nfsd", {.export_support = true,
                                                     .dcfs_policy = true}));
  ASSERT_THAT(Mkdir(Outside("/fuse")), IsOk());
  ASSERT_THAT(Mkdir(Outside("/client")), IsOk());
  absl::Status exported = fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(BackingMount(fuse->mountpoint().c_str(), Outside("/fuse"),
                                 nullptr, MS_BIND, nullptr));
    return InDebian({"/usr/sbin/exportfs", "-o",
                     "rw,sync,no_subtree_check,no_root_squash,fsid=7",
                     "127.0.0.1:/fuse"});
  });
  ASSERT_THAT(exported, IsOk());
  ASSERT_OK_AND_ASSIGN(bool v4_opens_the_name, KernelIsAtLeast(7, 0));
  for (NfsClientVersion version :
       {NfsClientVersion::kV3, NfsClientVersion::kV42}) {
    // The client keeps no name itself, so each call shows what nfsd has.
    absl::Status mounted = fuse->Serve([&] {
      return InDebian(
          Command("/bin/mount", NfsMountArgs(version, "127.0.0.1:/fuse",
                                             "/client", "lookupcache=none")));
    });
    ASSERT_THAT(mounted, IsOk());
    bool v3 = version == NfsClientVersion::kV3;
    std::string prefix = v3 ? "v3" : "v4";
    std::vector<std::string> stale =
        FailedCreate(*fuse, Outside("/client"), prefix + "_stale", ESTALE);
    std::vector<std::string> io =
        FailedCreate(*fuse, Outside("/client"), prefix + "_io", EIO);
    std::string_view next_create;
    if (v3) {
      EXPECT_THAT(stale,
                  ElementsAre("stat ENOENT [look]", "by a kernel thread",
                              "create ok [make make look]", "stat ok [look]",
                              "create ok []", "stat ok"));
      next_create = "create ENOENT [make]";
    } else if (v4_opens_the_name) {
      EXPECT_THAT(stale, ElementsAre("stat ENOENT [look]", "by a kernel thread",
                                     "create ok [make make]", "stat ok []",
                                     "create ok []", "stat ok"));
      next_create = "create ok [make]";
    } else {
      EXPECT_THAT(stale,
                  ElementsAre("stat ENOENT [look]", "by a kernel thread",
                              "create EEXIST [make make]", "stat ok [look]",
                              "create ok []", "stat ok"));
      next_create = "create EEXIST [make]";
    }
    EXPECT_THAT(io, ElementsAre("stat ENOENT [look]", "by a kernel thread",
                                "create EIO [make]", "stat ENOENT []",
                                next_create, "stat ok"));
    absl::Status unmounted =
        fuse->Serve([&] { return InDebian({"/bin/umount", "/client"}); });
    EXPECT_THAT(unmounted, IsOk());
  }
  absl::Status stopped = fuse->Serve([&]() -> absl::Status {
    RETURN_IF_ERROR(InDebian({"/usr/sbin/exportfs", "-ua"}));
    RETURN_IF_ERROR(InDebian({"/usr/sbin/exportfs", "-f"}));
    RETURN_IF_ERROR(stack->StopNfsdThreads());
    return BackingUmount2(Outside("/fuse"), 0);
  });
  EXPECT_THAT(stopped, IsOk());
}

}  // namespace
}  // namespace dcfs
