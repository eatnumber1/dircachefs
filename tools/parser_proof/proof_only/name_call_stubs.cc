// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of its calls that change what names hold
// (harness_name_call.cc): OpenNode, the switch to the caller, the close of a
// descriptor and bedrock's wrappers of the syscalls. Each checks what it is
// asked for against what dcfs was given, and fails or not.
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/name_call_ghost.h"

namespace dcfs {

NameCalls g_calls;

size_t NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return static_cast<size_t>(*reinterpret_cast<const int *>(&fd));
}
FileDescriptor Numbered(size_t number) {
  g_calls.descriptors[number].open = true;
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = static_cast<int>(number);
  return fd;
}

namespace {

// Whether a step fails, and with what.
absl::Status MayFail(const void *absl_nonnull step) {
  Check(g_calls.error == 0, "tried-again");
  if (!Either(step)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  g_calls.error = CarriedErrno(failed);
  return failed;
}

// The one syscall.
absl::Status Syscall() {
  Check(g_calls.as_caller, "as-the-daemon");
  Check(!g_calls.asked, "a-second-syscall");
  g_calls.asked = true;
  return MayFail("syscall");
}
void CheckCall(Call call) { Check(g_calls.call == call, "another-syscall"); }

// Whether `dir` is open on `id`, and was opened with `flags`.
bool IsOn(DirFd dir, InodeId id, int flags) {
  if (dir.descriptor() == nullptr) return false;
  const Descriptor &descriptor =
      g_calls.descriptors[NumberOf(*dir.descriptor())];
  return descriptor.open && descriptor.id == id && descriptor.flags == flags;
}
constexpr int kDirectoryFlags = O_RDONLY | O_DIRECTORY;
bool IsTheGiven(DirFd dir) {
  return dir.descriptor() != nullptr && NumberOf(*dir.descriptor()) == kGiven;
}

}  // namespace

absl::StatusOr<FileDescriptor> OpenNode(Context &, InodeId id, int flags) {
  Check(!g_calls.as_caller, "opened-as-the-caller");
  absl::Status may = MayFail("open");
  if (!may.ok()) return may;
  size_t number = g_calls.opened++;
  Check(number <= kSecond, "a-third-open");
  // (There is no place for it.)
  Assume(number <= kSecond);
  g_calls.descriptors[number] = {.id = id, .flags = flags};
  return Numbered(number);
}

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(&caller == g_calls.caller, "as-another");
  uint64_t raised = 0;
  if (g_calls.call == Call::kLink) {
    raised = uint64_t{1} << CAP_DAC_OVERRIDE |
             uint64_t{1} << CAP_DAC_READ_SEARCH | uint64_t{1} << CAP_FOWNER;
  }
  Check(required.ToKernel() == raised, "capabilities");
  Check(root == RootCapabilities::kTheDaemons, "root-capabilities");
  absl::Status may = MayFail("switch");
  if (!may.ok()) return may;
  g_calls.as_caller = true;
  body();
  g_calls.as_caller = false;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name that is
// given by `__asm__`. (The real one takes a FileDescriptor, which would close
// itself.)
absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeENS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  g_calls.descriptors[static_cast<size_t>(*fd)].open = false;
  *fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

using dcfs::Check;
using dcfs::g_calls;

absl::Status BackingRenameat2(DirFd olddirfd, std::string_view oldpath,
                              DirFd newdirfd, std::string_view newpath,
                              unsigned int flags) {
  dcfs::CheckCall(dcfs::Call::kRename);
  Check(dcfs::IsOn(olddirfd, dcfs::kParent, dcfs::kDirectoryFlags) &&
            dcfs::IsOn(newdirfd, g_calls.new_parent, dcfs::kDirectoryFlags),
        "directory");
  Check(oldpath == dcfs::kName && newpath == dcfs::kNewName, "name");
  Check(flags == g_calls.flags, "flags");
  return dcfs::Syscall();
}

absl::Status BackingLinkat(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           int flags) {
  dcfs::CheckCall(dcfs::Call::kLink);
  Check(dcfs::IsOn(olddirfd, dcfs::kSource, O_PATH | O_NOFOLLOW), "object");
  Check(dcfs::IsOn(newdirfd, dcfs::kParent, dcfs::kDirectoryFlags),
        "directory");
  Check(oldpath.empty() && newpath == dcfs::kName, "name");
  Check(flags == AT_EMPTY_PATH, "flags");
  return dcfs::Syscall();
}

absl::Status BackingUnlinkat(DirFd dirfd, std::string_view path, int flags) {
  dcfs::CheckCall(dcfs::Call::kUnlink);
  Check(dcfs::IsOn(dirfd, dcfs::kParent, dcfs::kDirectoryFlags), "directory");
  Check(path == dcfs::kName, "name");
  Check(std::cmp_equal(flags, static_cast<int>(g_calls.flags)), "flags");
  return dcfs::Syscall();
}

absl::Status BackingMkdirat(DirFd dirfd, std::string_view path, mode_t mode) {
  dcfs::CheckCall(dcfs::Call::kMkdir);
  Check(dcfs::IsTheGiven(dirfd), "directory");
  Check(path == dcfs::kName, "name");
  Check(mode == g_calls.mode, "mode");
  return dcfs::Syscall();
}

absl::Status BackingMknodat(DirFd dirfd, std::string_view path, mode_t mode,
                            dev_t dev) {
  dcfs::CheckCall(dcfs::Call::kMknod);
  Check(dcfs::IsTheGiven(dirfd), "directory");
  Check(path == dcfs::kName, "name");
  Check(mode == g_calls.mode, "mode");
  Check(dev == g_calls.device, "device");
  return dcfs::Syscall();
}

absl::Status BackingSymlinkat(std::string_view target, DirFd newdirfd,
                              std::string_view linkpath) {
  dcfs::CheckCall(dcfs::Call::kSymlink);
  Check(dcfs::IsTheGiven(newdirfd), "directory");
  Check(linkpath == dcfs::kName, "name");
  Check(target == dcfs::kTarget, "target");
  return dcfs::Syscall();
}

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t mode) {
  bool unnamed = g_calls.call == dcfs::Call::kTmpfile;
  Check(unnamed || g_calls.call == dcfs::Call::kCreate, "another-syscall");
  Check(dcfs::IsTheGiven(dirfd), "directory");
  Check(pathname == (unnamed ? "." : dcfs::kName), "name");
  auto given = static_cast<int>(g_calls.flags);
  Check(flags == (unnamed ? O_TMPFILE | O_RDWR | (given & O_EXCL)
                          : given | O_CREAT |
                                (g_calls.exclusive ? O_EXCL : O_NOFOLLOW)),
        "flags");
  Check(mode == g_calls.mode, "mode");
  absl::Status answer = dcfs::Syscall();
  if (!answer.ok()) return answer;
  return dcfs::Numbered(dcfs::kMade);
}

}  // namespace bedrock
