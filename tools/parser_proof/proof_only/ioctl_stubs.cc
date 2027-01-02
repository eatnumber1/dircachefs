// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of an ioctl on a file, beside data_stubs.cc:
// the object that is not open, the calls that dcfs/backing.cc makes, the
// caller's capabilities and memory, and the reply. Each stub is the contract of
// the function it is linked over, any failure of it included.
#include <asm-generic/errno.h>
#include <linux/capability.h>
#include <linux/fs.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/proc_dir.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/ioctl_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"

namespace dcfs {

IoctlGhost g_ioctl;

namespace {

// What ext4 writes of a label, with its NUL
// (fs/ext4/ioctl.c:ext4_ioctl_getlabel: EXT4_LABEL_MAX + 1, Linux v7.3-rc7).
constexpr size_t kLabelOfExt4 = 17;
// The same of xfs: fs/xfs/xfs_ioctl.c:xfs_ioc_getlabel, XFSLABEL_MAX + 1.
constexpr size_t kLabelOfXfs = 13;
constexpr int kMaxErrno = 4095;  // include/linux/err.h:MAX_ERRNO (Linux v6.18)

// Before any call on the object.
void CheckMayCall(const FileDescriptor &fd) {
  Check(IsOpen(NumberOf(fd)), "descriptor-not-open");
  Check(NumberOf(fd) == (g_data.file == nullptr ? kOwnFd : kSharedFd),
        "another-descriptor");
  Check(g_data.transactions == 0, "asked-in-a-transaction");
  Check(!g_data.asked, "asked-twice");
}

void CheckIsTheRequest(uint32_t cmd, std::string_view in, size_t out_size) {
  Check(cmd == g_ioctl.cmd && in.data() == g_ioctl.input.data() &&
            in.size() == g_ioctl.in_size && out_size == g_ioctl.out_size,
        "another-ioctl");
}

// The caller has the capabilities that /proc shows for it, and no others.
void CheckHasItsCapabilities(const Credentials &caller) {
  Check(g_ioctl.showed_all, "capabilities-not-read");
  CapabilitySet its_own;
  if (g_ioctl.sys_admin) its_own.Add(CAP_SYS_ADMIN);
  Check(caller.capabilities.ToKernel() == its_own.ToKernel(),
        "other-capabilities");
}

// How many bytes of its output the ioctl writes. These numbers are the
// kernel's, not dcfs's. FS_IOC_GETVERSION's and the labels' are of the claims
// getversion_sets_an_int_{ext4,xfs,btrfs}, label_sets_17_ext4,
// label_sets_13_xfs and label_sets_its_text_btrfs (fusewire's kernel/claims,
// proved of Linux v7.4 and not on its main yet). A version is an int of f2fs
// and nilfs2 too, and FS_IOC_GETFLAGS, FS_IOC_FSGETXATTR and FITRIM write all
// that they are asked for: read, with no claim (fs/file_attr.c:ioctl_getflags,
// copy_fsxattr_to_user, fs/ext4/ioctl.c, Linux v7.3-rc7).
size_t CountWritten() {
  if (g_ioctl.cmd == FS_IOC_GETVERSION) return sizeof(int);
  if (g_ioctl.cmd != FS_IOC_GETFSLABEL) return g_ioctl.out_size;
  switch (g_ioctl.label_of) {
    case LabelOf::kExt4:
      return kLabelOfExt4;
    case LabelOf::kXfs:
      return kLabelOfXfs;
    case LabelOf::kBtrfs:
      // The text alone, and never the last byte.
      return Any32UpTo("label", kLabelSize - 1);
    case LabelOf::kAnother:
      // Not known: no claim has it. All of it, as dcfs takes it.
      return g_ioctl.out_size;
  }
}

// The buffer, which comes zeroed (dcfs/backing.cc's IoctlBuffer), with what the
// ioctl writes into it.
std::string AnyOutput() {
  if (g_ioctl.out_size == 0) return {};
  g_ioctl.written = CountWritten();
  bool is_text =
      g_ioctl.cmd == FS_IOC_GETFSLABEL && g_ioctl.label_of == LabelOf::kBtrfs;
  // Each byte that a string holds in itself is set: of one that is not, crux
  // can read no word where strings of two lengths meet.
  std::string out;
  out.resize(out.capacity());
  static_assert(kLabelSize <= sizeof(std::string) - 2);
  for (size_t i = 0; i < kLabelSize; ++i) {
    char byte = static_cast<char>(Any32("output"));
    bool is_written = i < g_ioctl.written;
    Assume(!is_text || !is_written || byte != 0);
    g_ioctl.output[i] = is_written ? byte : '\0';
    out[i] = g_ioctl.output[i];
  }
  out.resize(g_ioctl.out_size);
  return out;
}

absl::Status AnyFailure() {
  absl::Status failed = AnyErrno();
  g_data.error = CarriedErrno(failed);
  return failed;
}

// An ioctl that changes the file: a mutation, as the caller. It may have
// changed it though it fails.
absl::StatusOr<std::string> AnySet(const Mutation &mutation,
                                   const Credentials &caller,
                                   const FileDescriptor &fd) {
  CheckMayCall(fd);
  CheckNames(mutation, kDataFile);
  Check(caller.uid == g_data.caller, "not-as-the-caller");
  Check(g_data.removed || g_data.marked, "asked-before-phase-1");
  Check(!g_data.row.known, "asked-with-known-attributes");
  g_data.asked = true;
  bool fails = Either("set");
  if (!fails || Either("changed-though-it-failed")) {
    ++g_data.changes;
    bool changes_xattr =
        g_ioctl.forwarded == Forwarded::kFlagsSet && g_ioctl.flags_change_xattr;
    if (changes_xattr) g_data.capability = Either("xattr-after");
  }
  if (fails) return AnyFailure();
  return AnyOutput();
}

}  // namespace

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(g_data.file == nullptr && id == kDataFile && !g_data.removed,
        "another-row");
  if (Either("no-row")) {
    g_data.refused = ESTALE;
    return absl::Status(absl::StatusCode::kNotFound, "");
  }
  if (Either("row-unread")) {
    absl::Status failed = AnyDatabaseError();
    g_data.refused = StatusToErrno(failed);
    return failed;
  }
  return CachedAttr();
}

// (No id here is a boundary stub's.)
absl::StatusOr<SubvolumeRow> GetSubvolume(Context &, InodeId) {
  Check(false, "asked-of-a-boundary-stub");
  return absl::Status(absl::StatusCode::kNotFound, "");
}

absl::StatusOr<std::string> IoctlFd(const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size) {
  CheckMayCall(fd);
  if (g_ioctl.cmd == FS_IOC_SETFLAGS) {
    // What the file's flags are, before they are set.
    Check(cmd == FS_IOC_GETFLAGS && in.empty() && out_size == sizeof(int),
          "another-ioctl");
    Check(!g_ioctl.compared, "asked-twice");
    if (Either("get")) return Refusal();
    g_ioctl.compared = true;
    auto bytes =
        std::bit_cast<std::array<char, sizeof(int)>>(g_ioctl.current_flags);
    return std::string(bytes.data(), bytes.size());
  }
  CheckIsTheRequest(cmd, in, out_size);
  g_data.asked = true;
  g_ioctl.forwarded = Forwarded::kAsRoot;
  if (Either("get")) return AnyFailure();
  return AnyOutput();
}
absl::StatusOr<std::string> IoctlFd(const Mutation &mutation,
                                    const Credentials &caller,
                                    const FileDescriptor &fd, unsigned int cmd,
                                    std::string_view in, size_t out_size) {
  CheckIsTheRequest(cmd, in, out_size);
  g_ioctl.forwarded = Forwarded::kAsTheCaller;
  return AnySet(mutation, caller, fd);
}
absl::StatusOr<std::string> FlagsSetFd(const Mutation &mutation,
                                       const Credentials &caller,
                                       const FileDescriptor &fd,
                                       std::string_view in, size_t out_size) {
  CheckIsTheRequest(FS_IOC_SETFLAGS, in, out_size);
  CheckHasItsCapabilities(caller);
  Check(!g_ioctl.flags_change_xattr ||
            g_data.row.capability == CachedCapability::kUnknown,
        "asked-with-a-known-xattr");
  Check(g_ioctl.compared, "casefold-not-asked");
  int wanted = std::bit_cast<int>(g_ioctl.input);
  Check(((wanted ^ g_ioctl.current_flags) & FS_CASEFOLD_FL) == 0,
        "casefold-changed");
  g_ioctl.forwarded = Forwarded::kFlagsSet;
  return AnySet(mutation, caller, fd);
}
// A failure of the filesystem is an answer, with the buffer as it was left: as
// it came, or written.
absl::StatusOr<IoctlAnswer> FilesystemIoctlFd(const Credentials &caller,
                                              const FileDescriptor &fd,
                                              unsigned int cmd,
                                              std::string_view in,
                                              size_t out_size) {
  CheckMayCall(fd);
  CheckIsTheRequest(cmd, in, out_size);
  Check(caller.uid == g_data.caller, "not-as-the-caller");
  CheckHasItsCapabilities(caller);
  g_data.asked = true;
  g_ioctl.forwarded = Forwarded::kOfFilesystem;
  if (Either("switch")) return AnyFailure();
  IoctlAnswer answer;
  if (Either("refused")) {
    g_ioctl.result = static_cast<int>(Any32("refusal"));
    Assume(g_ioctl.result > 0 && g_ioctl.result <= kMaxErrno);
    answer.result = -g_ioctl.result;
  }
  answer.out = AnyOutput();
  return answer;
}
absl::StatusOr<int> StopFilesystemFd(const Credentials &caller,
                                     const FileDescriptor &fd,
                                     std::optional<uint32_t> flag) {
  CheckMayCall(fd);
  Check(caller.uid == g_data.caller, "not-as-the-caller");
  CheckHasItsCapabilities(caller);
  if (flag.has_value()) {
    Check(g_ioctl.read && g_ioctl.read_error == 0, "flag-not-read");
    Check(*flag == g_ioctl.flag, "another-flag");
  }
  g_data.asked = true;
  g_ioctl.forwarded = Forwarded::kStop;
  g_ioctl.flag_sent = flag.has_value();
  if (Either("switch")) return AnyFailure();
  if (!Either("refused")) return 0;
  g_ioctl.result = static_cast<int>(Any32("refusal"));
  Assume(g_ioctl.result > 0 && g_ioctl.result <= kMaxErrno);
  return -g_ioctl.result;
}

// Of a directory. (It asks for flags alone, and answers nobody.) Where another
// change overlaps they are not kept, and nor is what was known before.
void LearnAtimeFlag(Context &ctx, Request &, InodeId id,
                    const FileDescriptor &fd,
                    absl::FunctionRef<bool()> still_so) {
  Check(id == kDataFile && IsOpen(NumberOf(fd)), "descriptor-not-open");
  Check(!ctx.keeps_atime.contains(id), "old-flags-kept");
  Check(g_data.in_flight || g_data.removed, "flags-with-no-mutation");
  Check(still_so() == g_data.owns, "flags-of-another-change-kept");
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, whose members these are.
absl::StatusOr<Credentials> FuseRequest::CallerWithItsCapabilities(
    const ProcDir &) const {
  if (Either("caller")) {
    return Refusal();
  }
  g_ioctl.showed_all = true;
  Credentials caller = {
      .uid = g_data.caller, .gid = 0, .groups = {}, .capabilities = {}};
  if (g_ioctl.sys_admin) caller.capabilities.Add(CAP_SYS_ADMIN);
  return caller;
}

absl::Status FuseRequest::ReadCallerMemory(uint64_t address,
                                           std::span<char> out) const {
  Check(g_ioctl.sys_admin, "read-for-a-caller-without-the-capability");
  Check(address == g_ioctl.arg && out.size() == sizeof(uint32_t),
        "another-address");
  Check(!g_ioctl.read, "read-twice");
  g_ioctl.read = true;
  if (Either("no-such-page")) {
    g_ioctl.no_such_page = true;
    absl::Status failed(absl::StatusCode::kOutOfRange, "");
    g_ioctl.read_error = StatusToErrno(failed);
    return failed;
  }
  if (Either("read")) {
    absl::Status failed = AnyErrno();
    // process_vm_readv gives none of the errnos with that code: EINVAL, EFAULT,
    // ENOMEM, ESRCH, EPERM and EINTR alone, or ENOSYS of a kernel without it
    // (mm/process_vm_access.c, Linux 6.12.122, 6.18.68 and 7.3.9).
    Assume(!absl::IsOutOfRange(failed));
    g_ioctl.read_error = CarriedErrno(failed);
    return failed;
  }
  auto bytes = std::bit_cast<std::array<char, sizeof(uint32_t)>>(g_ioctl.flag);
  absl::c_copy(bytes, out.begin());
  return absl::OkStatus();
}

absl::Status FuseRequest::ReplyIoctl(int result, std::string_view buf) {
  bool same = buf.size() <= kLabelSize;
  for (size_t i = 0; i < kLabelSize; ++i) {
    if (i < buf.size()) same = same && buf[i] == g_ioctl.output[i];
  }
  g_ioctl.reply_is_output = same;
  return CountReply(-result, buf.size());
}
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.

// What the compiler calls to compare bytes.
int CompareBytes(const unsigned char *absl_nonnull,
                 const unsigned char *absl_nonnull, size_t) __asm__("bcmp");
int CompareBytes(const unsigned char *absl_nonnull a,
                 const unsigned char *absl_nonnull b, size_t size) {
  std::span<const unsigned char> left = SpanOf(a, size);
  std::span<const unsigned char> right = SpanOf(b, size);
  int different = 0;
  for (size_t i = 0; i < size; ++i) different |= left[i] ^ right[i];
  return different;
}

// The flag of a stop in its line of the log (LOG: as log_stubs.cc has them).
void *absl_nonnull
LogNumber(void *absl_nonnull message, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIjEERS2_RKT_");
void *absl_nonnull LogNumber(void *absl_nonnull message,
                             const void *absl_nonnull) {
  return message;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
