// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Making a file handle and opening one (dcfs/file_handle.cc, as it is), for
// crux-llvm, over the two calls of the kernel, each of which gives any answer.
//
// Proved, for handles of any type and any bytes, of each length of kLengths:
// - FromFd asks for the handle of the descriptor itself, and FromDirEntry for
//   that of the name in the directory, following no symlink, each once and with
//   room for the largest handle there is;
// - the answer is the handle the kernel gave, whole, or its errno;
// - Open opens that handle, whole, once, on the source's mount with the flags
//   given; a directory's is opened on the mount that moves no access time
//   before, for its name alone, and is held until the other open is done;
// - OpenQuietly opens it on the mount that moves no access time alone;
// - without the mount that it needs an open is NotFound, and asks the kernel
//   for nothing but a directory's open on the mount that moves no access time,
//   which comes before the source's mount is looked for and is closed again;
// - an open that the kernel refuses is refused with the kernel's errno;
// - two handles are equal if their types and all their bytes are, and are not
//   if the first byte, the last, the type or the length differs.
//
// Not covered: other lengths, whose bytes are copied by the same calls; handles
// that differ in a byte between the first and the last; and
// what handle the kernel gives for which object, which file_handle_test.cc and
// handle_identity_test.cc ask it.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/file_handle.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/handle_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// chosen: none, one, btrfs's shortest and the most that there can be.
constexpr std::array<size_t, 4> kLengths = {0, 1, 20, MAX_HANDLE_SZ};

// The errno is the kernel's, if it refused.
void CheckError(const absl::Status &answer) {
  Check(answer.ok() == (g_kernel.error == 0), "answer");
  if (!answer.ok()) Check(StatusToErrno(answer) == g_kernel.error, "errno");
}

bool IsTheKernels(const FileHandle &handle) {
  if (handle.bytes.size() != g_kernel.length) return false;
  bool same = handle.handle_type == g_kernel.type;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < g_kernel.length; ++i) {
    same &= handle.bytes[i] == g_kernel.bytes[i];
  }
  return same;
}

bool Make() {
  bool of_name = Either("of a name");
  g_kernel.name = of_name ? "name" : "";
  g_kernel.name_flags = of_name ? 0 : AT_EMPTY_PATH;
  FileDescriptor object = Numbered(kObject);
  absl::StatusOr<FileHandle> handle =
      of_name ? FileHandle::FromDirEntry(object, "name")
              : FileHandle::FromFd(object);
  Check(g_kernel.calls == 1, "asked-once");
  CheckError(handle.status());
  if (handle.ok()) Check(IsTheKernels(*handle), "handle");
  return handle.ok();
}

FileHandle TheHandle() {
  FileHandle handle = {.handle_type = g_kernel.type, .bytes = {}};
  std::span<const uint8_t> bytes =
      std::span(g_kernel.bytes).first(g_kernel.length);
  handle.bytes.assign(bytes.begin(), bytes.end());
  return handle;
}

void CheckOpened(const FileDescriptor &opened) {
  int opens = g_kernel.is_directory && !g_kernel.quietly ? 2 : 1;
  Check(NumberOf(opened) == kFirstOpened + 1, "another-descriptor");
  Check(g_kernel.calls == opens, "opens");
}

// Each case is one of its own for crux, which follows no descriptor that may be
// one of two.
template <bool kQuietly, bool kHasSource, bool kHasNoAtime>
bool Open() {
  FileHandle handle = TheHandle();
  MountFds mounts;
  if constexpr (kHasSource) mounts.Set(Numbered(kSource));
  if constexpr (kHasNoAtime) mounts.SetNoAtime(Numbered(kNoAtime), {});
  g_kernel.quietly = kQuietly;
  mode_t mode = Any32("mode");
  g_kernel.is_directory = S_ISDIR(mode);
  g_kernel.flags = static_cast<int>(Any32("flags"));
  absl::StatusOr<FileDescriptor> opened =
      kQuietly ? handle.OpenQuietly(mounts, g_kernel.flags)
               : handle.Open(mounts, mode, g_kernel.flags);
  bool needs_no_atime = g_kernel.quietly || g_kernel.is_directory;
  bool found = (kQuietly || kHasSource) && (!needs_no_atime || kHasNoAtime);
  if (!found && g_kernel.error == 0) {
    Check(absl::IsNotFound(opened.status()), "no-mount");
    bool quiet_first = !kQuietly && kHasNoAtime && g_kernel.is_directory;
    Check(g_kernel.calls == (quiet_first ? 1 : 0), "asked-without-a-mount");
    Check(!g_kernel.holds_first, "first-left-open");
    return false;
  }
  CheckError(opened.status());
  Check(!g_kernel.holds_first, "first-left-open");
  if (opened.ok()) CheckOpened(*opened);
  return opened.ok();
}

template <bool kQuietly>
bool OpenOnAnyMounts() {
  bool has_no_atime = Either("a mount that moves no access time");
  if (Either("a source's mount")) {
    return has_no_atime ? Open<kQuietly, true, true>()
                        : Open<kQuietly, true, false>();
  }
  return has_no_atime ? Open<kQuietly, false, true>()
                      : Open<kQuietly, false, false>();
}

bool Compare() {
  FileHandle handle = TheHandle();
  FileHandle other = handle;
  other.handle_type = static_cast<int>(Any32("another type"));
  bool same = other.handle_type == g_kernel.type;
  if (Either("another byte") && g_kernel.length != 0) {
    // A comparison that stops early, or that starts late, misses one of them.
    uint8_t byte = static_cast<uint8_t>(Any32("byte"));
    if (Either("the first")) {
      same &= byte == other.bytes.front();
      other.bytes.front() = byte;
    } else {
      same &= byte == other.bytes.back();
      other.bytes.back() = byte;
    }
  }
  if (Either("another length")) {
    other.bytes.push_back(0);
    same = false;
  }
  bool equal = handle == other;
  Check(equal == same, "equal");
  return equal;
}

void Prove(size_t length) {
  g_kernel = {};
  g_kernel.type = static_cast<int>(Any32("type"));
  g_kernel.length = length;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) {
    g_kernel.bytes[i] = static_cast<uint8_t>(Any32("a byte"));
  }
  bool done = false;
  if (Either("make")) {
    done = Make();
  } else if (Either("open")) {
    done =
        Either("quietly") ? OpenOnAnyMounts<true>() : OpenOnAnyMounts<false>();
  } else {
    done = Compare();
  }
#ifdef VACUITY_ACCEPT
  Check(!done, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(done, "vacuity-refuse");
#endif
  static_cast<void>(done);
}

}  // namespace
}  // namespace dcfs

int main() {
#pragma clang loop unroll(full)
  for (size_t length : dcfs::kLengths) dcfs::Prove(length);
  return 0;
}
