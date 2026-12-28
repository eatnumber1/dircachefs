// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The two requests of a passthrough registration on /dev/fuse
// (fs/fuse/backing.c: fuse_backing_open and fuse_backing_close, Linux v7.2),
// each of which may fail with any errno.
#include <linux/fuse.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FUSE_DEV_IOC_* macros)

#include <cstdint>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "tools/parser_proof/backing_id_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

BackingIdGhost g_backing_id;

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names.

// The stub of the log knows an inode's number (log_ghost_stubs.cc): an int is
// told as one.
void *absl_nonnull
Number64(void *absl_nonnull message, const int64_t &number) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIlEERS2_RKT_");
void *absl_nonnull
Number32(void *absl_nonnull message, const int32_t &number) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIiEERS2_RKT_");
void *absl_nonnull Number32(void *absl_nonnull message, const int32_t &number) {
  return Number64(message, number);
}

// (bedrock/syscalls.cc has it so: the number, and -1 is the errno.)
absl::StatusOr<int>
CallWithFd(const FileDescriptor &fd, absl::FunctionRef<int(int)> call, std::string_view) __asm__(
    "_ZN7bedrock8syscalls12call_with_fdERKNS_14FileDescriptorEN4absl12l"
    "ts_2026081711FunctionRefIFiiEEENSt3__117basic_string_viewIcNS9_11ch"
    "ar_traitsIcEEEE");
absl::StatusOr<int> CallWithFd(const FileDescriptor &fd,
                               absl::FunctionRef<int(int)> call,
                               std::string_view) {
  static_assert(sizeof(fd) == sizeof(int));
  int result = call(*reinterpret_cast<const int *>(&fd));
  if (result != -1) return result;
  absl::Status failed = AnyErrno();
  g_backing_id.failed = Inlined(failed);
  return failed;
}

int Ioctl(int fd, uint64_t request,
          void *absl_nonnull argument) __asm__("ioctl");
int Ioctl(int fd, uint64_t request, void *absl_nonnull argument) {
  Check(fd == kDeviceFd, "another-device");
  g_backing_id.failed = 0;
  if (request == FUSE_DEV_IOC_BACKING_OPEN) {
    const auto &map = *static_cast<const struct fuse_backing_map *>(argument);
    Check(map.fd == kBackingFd && map.flags == 0 && map.padding == 0,
          "another-file");
    ++g_backing_id.opens;
    if (Either("open-fails")) return -1;
    g_backing_id.id = static_cast<int32_t>(Any32("id"));
    Assume(g_backing_id.id > 0);
    return g_backing_id.id;
  }
  Check(request == FUSE_DEV_IOC_BACKING_CLOSE, "another-request");
  Check(
      std::cmp_equal(*static_cast<const uint32_t *>(argument), g_backing_id.id),
      "another-id-closed");
  ++g_backing_id.closes;
  return Either("close-fails") ? -1 : 0;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
