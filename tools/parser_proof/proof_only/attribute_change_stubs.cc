// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of its changes of an object's attributes
// (harness_attribute_change.cc): each call on the backing filesystem is the
// stand-in that is proved against the kernel's own code
// (tools/kernel_proof/attribute_calls.h), made by whom the thread is then. The
// switch to the caller leaves the thread the capabilities that
// dcfs/as_caller.cc:CallerEffective does.
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/stat.h>
#include <linux/xattr.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/disk_wait.h"
#include "tools/kernel_proof/attribute_calls.h"
#include "tools/parser_proof/attribute_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

AttributeWorld g_attributes;

namespace {

constexpr std::string_view kPath = "/";

absl::Status StatusOf(int64_t answer) {
  if (answer == 0) return absl::OkStatus();
  return ErrnoToStatus(static_cast<int>(-answer), "");
}

// A call by an empty path is of the descriptor's own object.
void CheckIsTheObject(DirFd fd, std::string_view path) {
  Check(fd.descriptor() == g_attributes.given && path.empty(),
        "another-object");
}

// dcfs/as_caller.cc:CallerEffective, for the two kinds of root that a change of
// attributes has.
CapabilitySet Effective(const Credentials &caller, CapabilitySet required,
                        RootCapabilities root) {
  Check(root == RootCapabilities::kTheDaemons ||
            root == RootCapabilities::kTheDaemonsButCapFsetid,
        "another-kind-of-root");
  if (caller.uid != 0) {
    return CapabilitySet::FromKernel(caller.capabilities.ToKernel() |
                                     required.ToKernel());
  }
  CapabilitySet all = CapabilitySet::FromKernel(~uint64_t{0});
  if (root == RootCapabilities::kTheDaemonsButCapFsetid) {
    all.Remove(CAP_FSETID);
  }
  if (caller.lacks_cap_fowner) all.Remove(CAP_FOWNER);
  return all;
}

}  // namespace

int64_t WriteRefusal(const AttributeObject &object, int64_t of_the_bits) {
  return object.immutable ? -EPERM : of_the_bits;
}

int64_t KernelWritesRemoval(AttributeObject &object, AttributeCaller &caller,
                            const AttributeFate &fate) {
  bool append_only = std::exchange(object.append_only, false);
  int64_t answer =
      KernelFtruncate(object, caller, /*writable=*/true, object.size, fate);
  object.append_only = append_only;
  return answer;
}

AttributeCaller TheDaemon() {
  return {.fsuid = 0,
          .fsgid = 0,
          .other_group = 0,
          .cap_chown = true,
          .cap_fowner = true,
          .cap_fsetid = true,
          .write_refusal = 0,
          .size_limit = std::numeric_limits<uint64_t>::max(),
          .size_signal = false};
}

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root, DiskRef<void()> body) {
  AttributeWorld &world = g_attributes;
  Check(!world.as_caller, "switch-in-a-switch");
  CapabilitySet effective = Effective(caller, required, root);
  world.as = TheDaemon();
  world.as.fsuid = caller.uid;
  world.as.fsgid = caller.gid;
  // (A caller of no other group: its own stands for one.)
  world.as.other_group = caller.groups.empty() ? caller.gid : caller.groups[0];
  world.as.cap_chown = effective.Has(CAP_CHOWN);
  world.as.cap_fowner = effective.Has(CAP_FOWNER);
  world.as.cap_fsetid = effective.Has(CAP_FSETID);
  // man 7 capabilities: it passes the permission bits by.
  world.as.write_refusal = WriteRefusal(
      world.object, effective.Has(CAP_DAC_OVERRIDE) ? 0 : world.write_refusal);
  world.as_caller = true;
  body();
  world.as_caller = false;
  world.as = TheDaemon();
  return absl::OkStatus();
}

}  // namespace dcfs

namespace bedrock {

std::string ProcFdPath(const FileDescriptor &fd) {
  dcfs::Check(&fd == dcfs::g_attributes.given, "path-of-another");
  return std::string(dcfs::kPath);
}

absl::StatusOr<struct statx> BackingStatx(DirFd fd, std::string_view path,
                                          int flags, unsigned int mask) {
  dcfs::CheckIsTheObject(fd, path);
  constexpr unsigned int kAsked =
      STATX_MODE | STATX_UID | STATX_GID | STATX_SIZE;
  dcfs::Check(flags == AT_EMPTY_PATH && (mask & kAsked) == kAsked, "statx");
  struct statx stx = {};
  stx.stx_mode = static_cast<uint16_t>(dcfs::g_attributes.object.mode);
  stx.stx_uid = dcfs::g_attributes.object.owner;
  stx.stx_gid = dcfs::g_attributes.object.group;
  stx.stx_size = static_cast<uint64_t>(dcfs::g_attributes.object.size);
  if (dcfs::g_attributes.object.append_only) {
    stx.stx_attributes = STATX_ATTR_APPEND;
  }
  return stx;
}

// The object, opened anew to write: fs/namei.c:inode_permission, may_open,
// mnt_want_write
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view path,
                                             int flags, mode_t) {
  dcfs::Check(dir.descriptor() == nullptr && path == dcfs::kPath,
              "opened-another");
  dcfs::Check((flags & O_ACCMODE) == O_WRONLY && (flags & O_TRUNC) == 0,
              "open-flags");
  dcfs::Check(!dcfs::g_attributes.as_caller, "opened-as-the-caller");
  const dcfs::AttributeObject &object = dcfs::g_attributes.object;
  if (object.mount_refusal != 0) return dcfs::StatusOf(object.mount_refusal);
  int64_t refused = dcfs::WriteRefusal(object, /*of_the_bits=*/0);
  if (refused != 0) return dcfs::StatusOf(refused);
  if (object.append_only && (flags & O_APPEND) == 0) {
    return dcfs::StatusOf(-EPERM);
  }
  return FileDescriptor();
}

// The first byte that has data, or none.
absl::StatusOr<off_t> BackingLseek(const FileDescriptor &fd, off_t offset,
                                   int whence) {
  dcfs::Check(
      &fd != dcfs::g_attributes.given && offset == 0 && whence == kSeekData,
      "seek");
  // (Clang loads the value before it looks at the status, so there is one.)
  absl::StatusOr<off_t> at = dcfs::g_attributes.data_at;
  if (!dcfs::g_attributes.has_data) at = ErrnoToStatus(ENXIO, "");
  return at;
}

// SetidFactsTest.AFallocateInAnAppendOnlyFileTakesPrivilegeAsAWrite: of a byte
// that has data, or else of the one after the end, it takes of the object what
// a write does, and nothing else.
absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  dcfs::Check(&fd != world.given && world.as_caller, "fallocate-by-another");
  dcfs::Check(
      mode == FALLOC_FL_KEEP_SIZE && len == 1 &&
          offset == (world.has_data ? world.data_at : world.object.size),
      "allocates");
  return dcfs::StatusOf(
      dcfs::KernelWritesRemoval(world.object, world.as, world.fate));
}

absl::Status BackingFchmodat2(DirFd fd, std::string_view path, mode_t mode,
                              int flags) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  dcfs::CheckIsTheObject(fd, path);
  return dcfs::StatusOf(dcfs::KernelFchmodat2(
      world.object, world.as, mode, static_cast<uint32_t>(flags), world.fate));
}

absl::Status BackingFchownat(DirFd fd, std::string_view path, uid_t owner,
                             gid_t group, int flags) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  dcfs::CheckIsTheObject(fd, path);
  return dcfs::StatusOf(
      dcfs::KernelFchownat(world.object, world.as, owner, group,
                           static_cast<uint32_t>(flags), world.fate));
}

absl::Status BackingUtimensat(DirFd fd, std::string_view path,
                              const struct timespec times[2], int flags) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  dcfs::CheckIsTheObject(fd, path);
  constexpr size_t kTimes = 2;
  std::span<const struct timespec> given = SpanOf(times, kTimes);
  std::array<dcfs::AttributeTime, kTimes> both = {
      {{.seconds = given[0].tv_sec, .nanoseconds = given[0].tv_nsec},
       {.seconds = given[1].tv_sec, .nanoseconds = given[1].tv_nsec}}};
  return dcfs::StatusOf(dcfs::KernelUtimensat(
      world.object, world.as, &both, static_cast<uint32_t>(flags), world.fate));
}

// The file capability of the object, by its path: the one xattr that a change
// of attributes takes away.
absl::Status BackingRemovexattr(std::string_view path, std::string_view name) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  dcfs::Check(path == dcfs::kPath && name == XATTR_NAME_CAPS,
              "removed-another");
  dcfs::Check(!world.as_caller, "removed-as-the-caller");
  if (world.remove_capability_refusal != 0) {
    return dcfs::StatusOf(world.remove_capability_refusal);
  }
  if (!world.object.has_capability) return ErrnoToStatus(ENODATA, "");
  world.object.has_capability = false;
  return absl::OkStatus();
}

absl::Status BackingTruncate(std::string_view path, off_t length) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  dcfs::Check(path == dcfs::kPath, "truncated-another");
  return dcfs::StatusOf(
      dcfs::KernelTruncate(world.object, world.as, length, world.fate));
}

absl::Status BackingFtruncate(const FileDescriptor &fd, off_t length) {
  dcfs::AttributeWorld &world = dcfs::g_attributes;
  ++world.changes;
  return dcfs::StatusOf(dcfs::KernelFtruncate(world.object, world.as,
                                              /*writable=*/&fd != world.given,
                                              length, world.fate));
}

}  // namespace bedrock
