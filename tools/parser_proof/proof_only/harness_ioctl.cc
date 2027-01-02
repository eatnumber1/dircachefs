// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An ioctl on a file (dcfs/dir_cache_fs.cc: Ioctl and StopBacking, as they
// are, with AfterFailedIoctl, AttrChangePhase3 and the drop of what the kernel
// keeps), for crux-llvm, over the stubs of data_stubs.cc and ioctl_stubs.cc.
// One proof for each kind of request, by KIND.
//
// Proved, whatever fails, for a file that is open or not, removed or not, with
// a row in any state:
// - only the requests of the list are forwarded, each as what it is (as root,
//   as the caller, with the capabilities /proc shows), and of a 32-bit program
//   only those whose argument is the same there; any other is ENOTTY;
// - a set is a change of the file: marked before the call, and nothing that the
//   cache says after it is old, whether it succeeds or fails; nothing looks
//   for the request's interrupt; the kernel has been told to drop its
//   attributes before the reply, and after a failure too; the same of an xattr
//   that a set of the flags may change (btrfs.compression); a FS_IOC_SETFLAGS
//   never changes the casefold flag;
// - of a directory no flag is known from before a set, and a new one only if no
//   other change overlaps;
// - the bytes and the errno told are the filesystem's, and no more bytes than
//   it wrote, for the kernel copies as many to the caller as a reply has; those
//   of a failure only if it wrote them;
// - the flag of a stop is read only for a caller with CAP_SYS_ADMIN, and goes
//   down only if it was read; where the kernel cannot read it, ENOTTY.
//
// Assumed: a FS_IOC_FSSETXATTR leaves the casefold flag as it was. Nothing here
// looks at it: the kernel takes FS_XFLAG_CASEFOLD out of what it was sent and
// keeps the old flag (fs/file_attr.c:copy_fsxattr_from_user, vfs_fileattr_set,
// Linux v7.2 and v7.3-rc7; v6.18 has no such xflag).
//
// Not covered: a boundary stub (RefuseStub); the root directory with no row,
// which is told another errno than ESTALE (RequireAttr); inputs but of 4 bytes
// and none; outputs but of those, of 8 for FS_IOC_GETVERSION and of 20 for a
// label; how many bytes of a label a filesystem other than ext4, xfs and btrfs
// writes, which no claim has (CountWritten takes all of them); that each stub
// is what its function does (harness_calls.cc proves those of
// dcfs/backing.cc's); that a stop ends what it should. The caller is known by
// its uid alone, and by the capabilities that /proc shows where dcfs asks for
// them.

#include <linux/fs.h>
#include <linux/fuse.h>
#include <linux/magic.h>

#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/data_world.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/ioctl_ghost.h"

namespace dcfs {
namespace {

// What KIND says.
enum class Kind : uint8_t {
  kReads,
  kSetsFlags,
  kSetsXflags,
  kFilesystem,
  kStops,
  kNone
};
constexpr Kind kKind = Kind::KIND;
constexpr bool kSets = kKind == Kind::kSetsFlags || kKind == Kind::kSetsXflags;

constexpr uint32_t kReads[] = {FS_IOC_GETFLAGS, FS_IOC_FSGETXATTR,
                               FS_IOC_GETVERSION};
constexpr uint32_t kFilesystem[] = {FITRIM, FS_IOC_GETFSLABEL,
                                    FS_IOC_SETFSLABEL};

bool IsOneOf(std::span<const uint32_t> all, uint32_t cmd) {
  bool found = false;
  for (uint32_t one : all) found = found || one == cmd;
  return found;
}

uint32_t AnyCommand() {
  switch (kKind) {
    case Kind::kSetsFlags:
      return FS_IOC_SETFLAGS;
    case Kind::kSetsXflags:
      return FS_IOC_FSSETXATTR;
    case Kind::kStops:
      return static_cast<uint32_t>(kFsIocShutdown);
    case Kind::kReads:
    case Kind::kFilesystem:
    case Kind::kNone:
      break;
  }
  uint32_t cmd = Any32("cmd");
  if (kKind == Kind::kReads) Assume(IsOneOf(kReads, cmd));
  if (kKind == Kind::kFilesystem) Assume(IsOneOf(kFilesystem, cmd));
  if (kKind == Kind::kNone) {
    Assume(!IsOneOf(kReads, cmd) && !IsOneOf(kFilesystem, cmd));
    Assume(cmd != FS_IOC_SETFLAGS && cmd != FS_IOC_FSSETXATTR);
    Assume(cmd != static_cast<uint32_t>(kFsIocShutdown));
  }
  return cmd;
}

Forwarded Expected() {
  switch (kKind) {
    case Kind::kReads:
      return Forwarded::kAsRoot;
    case Kind::kSetsFlags:
      return Forwarded::kFlagsSet;
    case Kind::kSetsXflags:
      return Forwarded::kAsTheCaller;
    case Kind::kFilesystem:
      return Forwarded::kOfFilesystem;
    case Kind::kStops:
      return Forwarded::kStop;
    case Kind::kNone:
      return Forwarded::kNone;
  }
}

// Of a request that was not forwarded.
void CheckRefusal(int told) {
  Check(told != 0, "done-but-not-asked");
  Check(!g_data.marked, "marked-for-nothing");
  // One call for each name: of two in two branches the compiler makes one,
  // whose name is a choice, and crux cannot read it.
  int expected = EOPNOTSUPP;
  if (g_data.refused != 0) {
    expected = g_data.refused;
  } else if (g_ioctl.read_error == 0) {
    int wanted = std::bit_cast<int>(g_ioctl.input);
    Check(g_ioctl.compared &&
              ((wanted ^ g_ioctl.current_flags) & FS_CASEFOLD_FL) != 0,
          "refused-for-nothing");
  }
  Check((g_data.refused == 0 && g_ioctl.read_error != 0) || told == expected,
        "another-errno-of-a-refusal");
  int unread = g_ioctl.read_error == ENOSYS ? ENOTTY : g_ioctl.read_error;
  Check(g_data.refused != 0 || g_ioctl.read_error == 0 || told == unread,
        "stop-with-no-flag-read");
}

// The bytes told of an ioctl of the filesystem that failed: none where it wrote
// nothing into the caller's own.
size_t ToldOfAFailure() {
  bool written = false;
  for (size_t i = 0; i < kOutSize; ++i) {
    written = written || g_ioctl.output[i] != g_ioctl.input[i];
  }
  return g_ioctl.in_size == kOutSize && written ? g_ioctl.out_size : 0;
}

void CheckForwarded(int told) {
  Check(g_ioctl.forwarded == Expected(), "forwarded-as-another");
  if (kSets) {
    Check(g_data.dropped_at == g_data.changes, "the-kernels-kept");
  } else {
    Check(!g_data.marked, "marked-for-nothing");
  }
  if (kKind == Kind::kStops) {
    bool readable = g_ioctl.sys_admin && g_ioctl.read_error == 0;
    Check(g_ioctl.flag_sent == readable, "flag-sent");
    Check(g_ioctl.read_error == 0 || g_ioctl.no_such_page,
          "asked-though-not-read");
  }
  if (g_data.error != 0) {
    Check(told == g_data.error, "another-errno");
    Check(g_data.replies == 0, "reply-to-a-failure");
    return;
  }
  Check(told == g_ioctl.result, "another-errno");
  size_t size = g_ioctl.written;
  if (g_ioctl.result != 0) size = ToldOfAFailure();
  if (kKind == Kind::kStops) size = 0;
  Check(g_data.reply_count <= size, "more-than-was-written");
  Check(g_data.reply_count == size, "another-size");
  if (size != 0) Check(g_ioctl.reply_is_output, "other-bytes");
}

// The sizes that the kernel sends: a set has no output (_IOW), a get no input,
// and of the filesystem's requests one has no output.
void ChooseSizes() {
  bool in = kSets;
  bool out = !kSets;
  bool label = kKind == Kind::kFilesystem && g_ioctl.cmd == FS_IOC_GETFSLABEL;
  if (kKind == Kind::kFilesystem && !label) {
    in = Either("input");
    out = !in || Either("output");
  }
  g_ioctl.in_size = in ? kOutSize : 0;
  g_ioctl.out_size = out ? kOutSize : 0;
  if (label) g_ioctl.out_size = kLabelSize;
  if (kKind == Kind::kReads && g_ioctl.cmd == FS_IOC_GETVERSION) {
    g_ioctl.out_size = kVersionSize;
  }
}

// The filesystem, as dcfs knows it by its type, of which only the label's
// length is taken: the rest is World's.
void ChooseFilesystem(BackingFilesystem &filesystem) {
  auto choose = [&](LabelOf which, int64_t f_type) {
    g_ioctl.label_of = which;
    filesystem.label_bytes = BackingFilesystemFor(f_type, "7.4").label_bytes;
  };
  if (Either("ext4")) {
    choose(LabelOf::kExt4, EXT4_SUPER_MAGIC);
  } else if (Either("xfs")) {
    choose(LabelOf::kXfs, XFS_SUPER_MAGIC);
  } else if (Either("btrfs")) {
    choose(LabelOf::kBtrfs, BTRFS_SUPER_MAGIC);
  }
}

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  World world;
  if (kKind == Kind::kSetsFlags && Either("flags-change-an-xattr")) {
    g_ioctl.flags_change_xattr = true;
    world.FlagsChangeTheXattr();
  }
  DirCacheFS &fs = world.MayBeClosed().Start(/*two=*/false);
  if (kKind == Kind::kSetsFlags) world.context().keeps_atime.insert(kDataFile);
  g_ioctl.cmd = AnyCommand();
  g_ioctl.arg = Any64("arg");
  for (char &byte : g_ioctl.input) byte = static_cast<char>(Any32("input"));
  ChooseSizes();
  if (kKind == Kind::kFilesystem) {
    ChooseFilesystem(world.context().filesystem);
  }
  g_ioctl.sys_admin = Either("sys-admin");
  g_ioctl.current_flags = static_cast<int>(Any32("current"));
  g_ioctl.flag = Any32("flag");
  uint32_t flags = Any32("flags");
  Storage<FuseRequest> request;

  absl::Status answer =
      fs.Ioctl(state, request.value, kDataFile, g_ioctl.cmd, g_ioctl.arg, flags,
               std::string_view(g_ioctl.input.data(), g_ioctl.in_size),
               g_ioctl.out_size);

  Check(g_data.replies == 1 || !answer.ok(), "no-reply");
  Check(!g_data.replied_in_flight, "reply-with-the-mutation-in-flight");
  CheckTheRowIsTrue();
  int told = g_data.replies == 0 ? StatusToErrno(answer) : g_data.reply_errno;
  constexpr bool kSameInCompat =
      kKind == Kind::kFilesystem || kKind == Kind::kStops;
  if (kKind == Kind::kNone ||
      ((flags & FUSE_IOCTL_COMPAT) != 0 && !kSameInCompat)) {
    Check(!g_data.asked && !g_ioctl.compared, "forwarded-though-not-listed");
    Check(told == ENOTTY, "not-enotty");
  } else if (g_data.asked) {
    CheckForwarded(told);
  } else {
    CheckRefusal(told);
  }
#ifdef VACUITY_ACCEPT
  if (told == 0 || kKind == Kind::kNone) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (told != 0) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
