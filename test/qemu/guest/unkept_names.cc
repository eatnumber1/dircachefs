// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/unkept_names.h"

#include <fcntl.h>
#include <linux/fs.h>
#include <linux/fscrypt.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/syscalls.h"

// The requests of fscrypt (linux/fscrypt.h) that these make.
namespace bedrock {
template <>
struct IoctlRequest<FS_IOC_ADD_ENCRYPTION_KEY> {
  static constexpr std::string_view kName = "FS_IOC_ADD_ENCRYPTION_KEY";
  using Argument = fscrypt_add_key_arg *;
};
template <>
struct IoctlRequest<FS_IOC_REMOVE_ENCRYPTION_KEY> {
  static constexpr std::string_view kName = "FS_IOC_REMOVE_ENCRYPTION_KEY";
  using Argument = fscrypt_remove_key_arg *;
};
// (The number has the size of the first policy, and the argument its version.)
template <>
struct IoctlRequest<FS_IOC_SET_ENCRYPTION_POLICY> {
  static constexpr std::string_view kName = "FS_IOC_SET_ENCRYPTION_POLICY";
  using Argument = const fscrypt_policy_v2 *;
};
}  // namespace bedrock

namespace dcfs {
namespace {

absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

// A key of the most bytes that there may be, any will do.
struct Key {
  fscrypt_add_key_arg &get() {
    return *reinterpret_cast<fscrypt_add_key_arg *>(&buf.front());
  }
  alignas(fscrypt_add_key_arg)
      std::array<unsigned char,
                 sizeof(fscrypt_add_key_arg) + FSCRYPT_MAX_KEY_SIZE> buf = {};
};

}  // namespace

absl::StatusOr<fscrypt_key_specifier> AddKey(std::string_view path) {
  constexpr unsigned char kKeyByte = 7;
  Key key;
  std::ranges::fill(std::span(key.buf).last(FSCRYPT_MAX_KEY_SIZE), kKeyByte);
  key.get().key_spec.type = FSCRYPT_KEY_SPEC_TYPE_IDENTIFIER;
  key.get().raw_size = FSCRYPT_MAX_KEY_SIZE;
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(path));
  RETURN_IF_ERROR(
      BackingIoctl<FS_IOC_ADD_ENCRYPTION_KEY>(fd, &key.get()).status());
  return key.get().key_spec;
}

absl::Status RemoveKey(std::string_view path,
                       const fscrypt_key_specifier &key) {
  fscrypt_remove_key_arg removed = {};
  removed.key_spec = key;
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(path));
  return BackingIoctl<FS_IOC_REMOVE_ENCRYPTION_KEY>(fd, &removed).status();
}

absl::Status Encrypt(std::string_view path) {
  ASSIGN_OR_RETURN(fscrypt_key_specifier key, AddKey(path));
  fscrypt_policy_v2 policy = {};
  policy.version = FSCRYPT_POLICY_V2;
  policy.contents_encryption_mode = FSCRYPT_MODE_AES_256_XTS;
  policy.filenames_encryption_mode = FSCRYPT_MODE_AES_256_CTS;
  std::ranges::copy(key.u.identifier, std::begin(policy.master_key_identifier));
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(path));
  return BackingIoctl<FS_IOC_SET_ENCRYPTION_POLICY>(fd, &policy).status();
}

absl::Status FoldCase(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, OpenDirectory(path));
  int flags = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFLAGS>(fd, &flags).status());
  flags |= FS_CASEFOLD_FL;
  return BackingIoctl<FS_IOC_SETFLAGS>(fd, &flags).status();
}

}  // namespace dcfs
