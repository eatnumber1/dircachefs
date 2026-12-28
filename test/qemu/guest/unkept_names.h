// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_UNKEPT_NAMES_H_
#define TEST_QEMU_GUEST_UNKEPT_NAMES_H_

#include <linux/fscrypt.h>

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

// Directories whose names dcfs cannot keep (WhyNamesCannotBeKept in
// dcfs/backing.h), on an ext4 made with -O casefold,encrypt -E encoding=utf8.
namespace dcfs {

// chattr +F of the empty directory `path`.
absl::Status FoldCase(std::string_view path);

// Has what is made in the empty directory `path` encrypted, with AddKey's key.
absl::Status Encrypt(std::string_view path);

// Gives the filesystem of `path` a key, always the same: which one it is.
absl::StatusOr<fscrypt_key_specifier> AddKey(std::string_view path);

// Takes that key from the filesystem of `path`.
absl::Status RemoveKey(std::string_view path, const fscrypt_key_specifier &key);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_UNKEPT_NAMES_H_
