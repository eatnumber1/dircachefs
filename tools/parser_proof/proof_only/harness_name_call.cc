// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The calls of dcfs that change what names hold (dcfs/backing.cc: RenameAt,
// LinkAt with LinkFd, UnlinkAt, MkdirAt, MknodAt, SymlinkAt, CreateAt and
// TmpfileAt, as they are, with AsCallerRaising), for crux-llvm, over stubs of
// OpenNode, of the switch to the caller and of bedrock's wrappers of the
// syscalls (name_call_stubs.cc).
//
// Proved, for any flags, mode, device and caller, and whatever fails:
// - One syscall is made, the right one, with the directories, names, flags,
//   mode, device and target that dcfs was given, each in its place. A CREATE
//   opens nothing that has its name already (O_EXCL). On NFS it says so only
//   if dcfs was asked to, and then takes no delegation (O_DIRECT, without the
//   O_APPEND that the client refuses beside it, unless dcfs was asked for
//   both). Else it follows no symlink there and waits for nobody (O_NOFOLLOW,
//   O_NONBLOCK).
// - It is made as the caller, and what comes before it is not. With no
//   capability but the caller's, and those that LinkFd names; and CAP_FSETID,
//   if it makes a file for a caller whose groups dcfs does not know, unless the
//   filesystem judges the caller itself.
// - The directories are opened to be read, and the object that a link names by
//   its path alone, both still open at the syscall and closed after it.
// - The answer is OK exactly if nothing failed, and else has the errno of what
//   did, after which nothing more is tried. A CREATE's and a TMPFILE's
//   descriptor is the one that the syscall gave.
// - But a CREATE on NFS that dcfs was not asked to make exclusive always looks,
//   once, at what it has opened, or if the syscall failed or was not made, at
//   what is at the name, a symlink itself. If that is no regular file the
//   answer is EEXIST, whatever the syscall said, and the descriptor is closed.
//   If the look fails the answer is the syscall's.
//
// Not covered: OpenNode, RunAsCaller and the wrappers, of which the first two
// have proofs of their own (harness_open_node.cc, dcfs/as_caller_test.cc);
// names of any other text than these; a caller with supplementary groups; and
// that dcfs's events are told.
//
// A run is of one CALL.

#include <fcntl.h>

#include <cerrno>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/name_call_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

constexpr Call kCall = Call::CALL;

absl::Status DescriptorOf(absl::StatusOr<FileDescriptor> made) {
  Check(!made.ok() || NumberOf(*made) == kMade, "another-descriptor");
  return made.status();
}

absl::Status Ask(Context &ctx, const Credentials &caller,
                 const FileDescriptor &given) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  auto flags = static_cast<int>(g_calls.flags);
  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  switch (kCall) {
    case Call::kRename:
      return RenameAt(ctx, state, mutation.value, caller, kParent, kName,
                      g_calls.new_parent, kNewName, g_calls.flags);
    case Call::kLink:
      return LinkAt(ctx, state, mutation.value, caller, kSource, kParent,
                    kName);
    case Call::kUnlink:
      return UnlinkAt(ctx, state, mutation.value, caller, kParent, kName,
                      flags);
    case Call::kMkdir:
      return MkdirAt(ctx, state, mutation.value, caller, given, kName,
                     g_calls.mode);
    case Call::kMknod:
      return MknodAt(ctx, state, mutation.value, caller, given, kName,
                     g_calls.mode, g_calls.device);
    case Call::kSymlink:
      return SymlinkAt(ctx, state, mutation.value, caller, given, kName,
                       kTarget);
    case Call::kCreate:
      return DescriptorOf(CreateAt(ctx, state, mutation.value, caller, given,
                                   kName, flags, g_calls.mode));
    case Call::kTmpfile:
      return DescriptorOf(
          TmpfileAt(ctx, state, caller, given, flags, g_calls.mode));
  }
  __builtin_unreachable();
}

// Any caller without supplementary groups.
Credentials AnyCaller() {
  Credentials caller = {};
  caller.uid = Any32("uid");
  caller.gid = Any32("gid");
  caller.umask = Any32("umask");
  caller.groups_unknown = Either("groups-unknown");
  caller.cap_fsetid_over_inode = Either("cap-fsetid-over-inode");
  caller.cap_fsetid_wrt_inode = Either("cap-fsetid-wrt-inode");
  caller.lacks_cap_fowner = Either("lacks-cap-fowner");
  caller.lacks_cap_sys_resource = Either("lacks-cap-sys-resource");
  caller.capabilities = CapabilitySet::FromKernel(Any64("capabilities"));
  return caller;
}

void Prove() {
  Credentials caller = AnyCaller();
  g_calls.call = kCall;
  g_calls.caller = &caller;
  g_calls.flags = Any32("flags");
  g_calls.mode = Any32("mode");
  g_calls.device = Any64("device");
  if (Either("one-directory")) g_calls.new_parent = kParent;
  XattrContext ctx;
  g_calls.exclusive = Either("exclusive");
  ctx.get().filesystem.exclusive_create_keeps_times = g_calls.exclusive;
  g_calls.server_judges = Either("server-judges");
  ctx.get().filesystem.checks_the_requester = g_calls.server_judges;
  std::optional<FileDescriptor> given = Numbered(kGiven);

  absl::Status answer = Ask(ctx.get(), caller, *given);

  int error = g_calls.no_file_is_there ? EEXIST : g_calls.error;
  Check(answer.ok() == (error == 0), "answer");
  Check(answer.ok() || CarriedErrno(answer) == error, "errno");
  Check(!answer.ok() || g_calls.asked, "no-syscall");
  bool may_find_another = kCall == Call::kCreate && !g_calls.exclusive &&
                          (g_calls.flags & O_EXCL) == 0;
  Check(g_calls.looked == may_find_another, "no-look");
  Check(!g_calls.descriptors[kFirst].open && !g_calls.descriptors[kSecond].open,
        "left-open");
  Check(answer.ok() || !g_calls.descriptors[kMade].open, "left-open");
#ifdef VACUITY_ACCEPT
  Check(!answer.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !g_calls.asked, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
