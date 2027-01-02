// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The functions of dcfs/backing.cc, as they are, that make one kind of call on
// an open file, for crux-llvm, over the stubs of the calls and of the switch to
// the caller (calls_stubs.cc). One proof for each, by CALL.
//
// Proved, for every answer of the calls, a refused switch among them:
// - ReadFile, buffered: the bytes told are the file's, from the place that was
//   asked for, all that it has there up to what was asked for, however the
//   kernel cuts the reads; an error is the call's own, and nothing is read
//   after it or after the file's end;
// - ReadAhead: one POSIX_FADV_WILLNEED, for the bytes that were asked for; the
//   errno is the kernel's;
// - CopyFileRangeFd and FallocateFd: one call, as it was asked for, with the
//   caller's rights and CAP_FSETID; the count and the errno are the kernel's;
// - IoctlFd (as root and as the caller), FlagsSetFd and FilesystemIoctlFd: one
//   call, on a buffer of FSLABEL_MAX bytes that holds the input and then zeros;
//   what is told is that buffer as the filesystem left it, and the errno its
//   own;
// - FilesystemIoctlFd of FS_IOC_GETFSLABEL: two calls, or one that fails; what
//   is told is every byte that the filesystem wrote and there is room for, and
//   no other, however many it writes; if the label changes between the two, no
//   more than one of them wrote, each byte written by one of them;
// - StopFilesystemFd: a flag that could not be read goes down as no address.
//
// Not covered: a hint of size 0, which the kernel takes for all up to the
// file's end (posix_fadvise(2)); a read of more than kMostRead bytes (the loop
// is the same for the rest after any of them); a file that changes between two
// reads; direct I/O, whose buffer's address crux cannot reckon with
// (dcfs/backing_test.cc has it); an ioctl's bytes beside those of kWatched, and
// other sizes than those of the allowlist's requests, the label's 256 bytes
// among them (crux takes minutes over them; the code asks nothing of the size
// but the length of what it copies).
// The caller is known by its uid alone. WriteFile has its own proof
// (harness_write_file.cc).

#include <linux/capability.h>
#include <linux/fs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/calls_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// What CALL says.
enum class Call : uint8_t {
  kRead,
  kReadAhead,
  kCopy,
  kFallocate,
  kIoctl,
  kIoctlAsCaller,
  kSetFlags,
  kFilesystemIoctl,
  kLabel,
  kStop
};
constexpr Call kCall = Call::CALL;

// A descriptor of the number; it is never closed.
union Descriptor {
  explicit Descriptor(int fd) : number(fd) {}
  Descriptor(const Descriptor &) = delete;
  Descriptor &operator=(const Descriptor &) = delete;
  Descriptor(Descriptor &&) = delete;
  Descriptor &operator=(Descriptor &&) = delete;
  ~Descriptor() {}
  int number;
  FileDescriptor value;
};

// A function tells the errno that ended its calls, or OK.
void CheckFailure(const absl::Status &told) {
  Check(
      told.ok() == (g_calls.error == 0) && CarriedErrno(told) == g_calls.error,
      "another-errno");
}

// As a reply has it: 0, or the errno's negative.
int ResultOfTheCall() { return -g_calls.error; }

absl::Status ProveRead(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  CrucibleHavocMemory(g_calls.bytes.data(), g_calls.bytes.size());
  g_calls.file_size = Any64("file-size");
  g_calls.size = Any64("size");
  Assume(g_calls.size <= kMostRead);
  absl::StatusOr<std::string> read =
      ReadFile(fd, g_calls.size, g_calls.offset, FileIo::kBuffered);
  CheckFailure(read.status());
  if (!read.ok()) return read.status();
  Check(read->size() == g_calls.taken, "another-size");
  Check(g_calls.taken == g_calls.size || g_calls.at_end, "short-of-the-end");
  size_t at = Any64("at");
  Assume(at < kMostRead);
  if (at < read->size()) {
    Check((*read)[at] == g_calls.bytes.at(at), "other-bytes");
  }
  return absl::OkStatus();
}

absl::Status ProveReadAhead(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  g_calls.size = Any64("size");
  absl::Status told = ReadAhead(fd, g_calls.size, g_calls.offset);
  CheckFailure(told);
  return told;
}

absl::Status ProveCopy(const Credentials &caller, const FileDescriptor &from,
                       const FileDescriptor &to) {
  AssertMayWaitForDisk();
  g_calls.size = Any64("size");
  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  absl::StatusOr<size_t> copied =
      CopyFileRangeFd(mutation.value, caller, from, g_calls.offset, to,
                      g_calls.offset_out, g_calls.size, g_calls.flags);
  CheckFailure(copied.status());
  if (copied.ok()) Check(*copied == g_calls.count, "another-count-told");
  return copied.status();
}

absl::Status ProveFallocate(const Credentials &caller,
                            const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  g_calls.size = Any64("size");
  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  absl::Status told =
      FallocateFd(mutation.value, caller, fd, static_cast<int>(g_calls.flags),
                  g_calls.offset, static_cast<off_t>(g_calls.size));
  CheckFailure(told);
  return told;
}

void CheckOut(std::string_view out, size_t size) {
  Check(out.size() == size, "another-size");
  for (size_t i = 0; i < kWatched.size(); ++i) {
    size_t at = kWatched.at(i);
    if (at < size) Check(out[at] == g_calls.out.at(i), "other-bytes");
  }
}

// The sizes of the input and of the output, as the requests of the allowlist
// have them (dcfs/forwarded_ioctls.h: kForwardedIoctls).
struct Sizes {
  size_t in;
  size_t out;
};
constexpr Sizes kGetSizes[] = {{.in = 0, .out = sizeof(int64_t)},
                               {.in = 0, .out = sizeof(struct fsxattr)}};
constexpr Sizes kSetSizes[] = {{.in = sizeof(int64_t), .out = 0},
                               {.in = sizeof(struct fsxattr), .out = 0}};
constexpr Sizes kTrimSizes[] = {
    {.in = sizeof(struct fstrim_range), .out = sizeof(struct fstrim_range)}};

absl::StatusOr<std::string> SetOrGet(const Credentials &caller,
                                     const FileDescriptor &fd, unsigned int cmd,
                                     std::string_view in, size_t out_size) {
  AssertMayWaitForDisk();
  if (kCall == Call::kIoctl) return IoctlFd(fd, cmd, in, out_size);
  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  if (kCall == Call::kSetFlags) {
    return FlagsSetFd(mutation.value, caller, fd, in, out_size);
  }
  return IoctlFd(mutation.value, caller, fd, cmd, in, out_size);
}

absl::Status ProveIoctl(const Credentials &caller, const FileDescriptor &fd,
                        const Sizes &sizes) {
  AssertMayWaitForDisk();
  std::array<char, FSLABEL_MAX> bytes{};
  for (size_t i = 0; i < kWatched.size(); ++i) {
    size_t at = kWatched.at(i);
    if (at >= sizes.in) continue;
    bytes.at(at) = static_cast<char>(Any32("in"));
    g_calls.in.at(i) = bytes.at(at);
  }
  size_t out_size = sizes.out;
  g_calls.request = kCall == Call::kSetFlags ? FS_IOC_SETFLAGS : Any32("cmd");
  auto cmd = static_cast<unsigned int>(g_calls.request);
  if (kCall == Call::kFilesystemIoctl) Assume(cmd != FS_IOC_GETFSLABEL);
  std::string_view in(bytes.data(), sizes.in);
  if (kCall == Call::kFilesystemIoctl) {
    absl::StatusOr<IoctlAnswer> answer =
        FilesystemIoctlFd(caller, fd, cmd, in, out_size);
    Check(answer.ok() != g_calls.refused, "another-errno");
    if (!answer.ok()) return answer.status();
    CheckOut(answer->out, out_size);
    Check(answer->result == ResultOfTheCall(), "another-result");
    return absl::OkStatus();
  }
  absl::StatusOr<std::string> out = SetOrGet(caller, fd, cmd, in, out_size);
  CheckFailure(out.status());
  if (out.ok()) CheckOut(*out, out_size);
  return out.status();
}

absl::Status ProveIoctls(const Credentials &caller, const FileDescriptor &fd) {
  std::span<const Sizes> all = kSetSizes;
  if (kCall == Call::kIoctl) all = kGetSizes;
  if (kCall == Call::kFilesystemIoctl) all = kTrimSizes;
  for (const Sizes &sizes : all.first(all.size() - 1)) {
    if (Either("these-sizes")) return ProveIoctl(caller, fd, sizes);
  }
  return ProveIoctl(caller, fd, all.back());
}

bool IsWritten(const WrittenLabel &label, size_t at, char byte) {
  return at < label.size && label.bytes.at(at) == byte;
}

absl::Status ProveLabel(const Credentials &caller, const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  g_calls.request = FS_IOC_GETFSLABEL;
  g_calls.on_label = true;
  absl::StatusOr<IoctlAnswer> answer =
      FilesystemIoctlFd(caller, fd, FS_IOC_GETFSLABEL, "", kLabelRoom);
  Check(answer.ok() != g_calls.refused, "another-errno");
  if (!answer.ok()) return answer.status();
  Check(answer->result == ResultOfTheCall(), "another-result");
  // (The bytes of a failure are told to nobody: harness_ioctl.cc.)
  if (answer->result != 0) return absl::OkStatus();
  Check(g_calls.calls == 2, "not-two-calls");
  const auto &[first, second] = g_calls.labels;
  size_t told = answer->out.size();
  Check(told <= kLabelRoom && (told <= first.size || told <= second.size),
        "more-than-was-written");
  Check(!g_calls.label_stays || told == first.size || told == kLabelRoom,
        "less-than-was-written");
  for (size_t i = 0; i < kLabelRoom; ++i) {
    if (i >= told) continue;
    char byte = answer->out[i];
    Check(IsWritten(first, i, byte) || IsWritten(second, i, byte),
          "other-bytes");
  }
  return absl::OkStatus();
}

absl::Status ProveStop(const Credentials &caller, const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  g_calls.request = kFsIocShutdown;
  g_calls.on_flag = true;
  g_calls.flags = Any32("flag");
  g_calls.null_argument = Either("null");
  std::optional<uint32_t> flag;
  if (!g_calls.null_argument) flag = g_calls.flags;
  absl::StatusOr<int> answer = StopFilesystemFd(caller, fd, flag);
  Check(answer.ok() != g_calls.refused, "another-errno");
  if (!answer.ok()) return answer.status();
  Check(*answer == ResultOfTheCall(), "another-result");
  return absl::OkStatus();
}

absl::Status ProveCall(const Credentials &caller, const FileDescriptor &fd,
                       const FileDescriptor &other) {
  switch (kCall) {
    case Call::kRead:
      return ProveRead(fd);
    case Call::kReadAhead:
      return ProveReadAhead(fd);
    case Call::kCopy:
      return ProveCopy(caller, fd, other);
    case Call::kFallocate:
      return ProveFallocate(caller, fd);
    case Call::kIoctl:
    case Call::kIoctlAsCaller:
    case Call::kSetFlags:
    case Call::kFilesystemIoctl:
      return ProveIoctls(caller, fd);
    case Call::kLabel:
      return ProveLabel(caller, fd);
    case Call::kStop:
      return ProveStop(caller, fd);
  }
}

void Prove() {
  g_calls.switches = kCall != Call::kRead && kCall != Call::kReadAhead &&
                     kCall != Call::kIoctl;
  g_calls.caller = Any32("uid");
  if (kCall == Call::kCopy || kCall == Call::kFallocate) {
    g_calls.required = uint64_t{1} << CAP_FSETID;
  }
  if (kCall == Call::kFilesystemIoctl || kCall == Call::kLabel ||
      kCall == Call::kStop) {
    g_calls.root = RootCapabilities::kItsOwn;
  }
  if (kCall == Call::kSetFlags) {
    g_calls.root = RootCapabilities::kTheDaemonsButItsOwnSysResource;
  }
  g_calls.offset = static_cast<off_t>(Any64("offset"));
  // chosen: far above any file's size, so that no sum with a length overflows.
  constexpr off_t kFar = off_t{1} << 62;
  Assume(g_calls.offset >= 0 && g_calls.offset <= kFar);
  g_calls.offset_out = static_cast<off_t>(Any64("offset-out"));
  g_calls.flags = Any32("flags");
  Credentials caller = {
      .uid = g_calls.caller, .gid = 0, .groups = {}, .capabilities = {}};
  Descriptor fd(kFirstFd);
  Descriptor other(kSecondFd);

  [[maybe_unused]] bool done = ProveCall(caller, fd.value, other.value).ok();

  if (kCall != Call::kRead && kCall != Call::kLabel) {
    Check(g_calls.calls == (g_calls.refused ? 0 : 1), "not-one-call");
  }
#ifdef VACUITY_ACCEPT
  if (done) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!done) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
