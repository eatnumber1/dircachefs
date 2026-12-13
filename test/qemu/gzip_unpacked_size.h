// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a guest's initramfs archive unpacks to (README.md, "Guest image
// margin").
#ifndef TEST_QEMU_GZIP_UNPACKED_SIZE_H_
#define TEST_QEMU_GZIP_UNPACKED_SIZE_H_

#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs::guest_margin {

// The bytes of `archive`, a concatenation of gzip members (the kernel unpacks
// an image and the archives appended to it one after the other), unpacked
// and joined, with zero bytes allowed between and after the members (the UML
// runner pads an archive to four bytes). An error for no member, for bytes
// that are neither a member nor zeros, for a member that ends early and for
// one whose deflate data or CRC is wrong.
absl::StatusOr<std::string> Gunzip(std::string_view archive);

}  // namespace dcfs::guest_margin

#endif  // TEST_QEMU_GZIP_UNPACKED_SIZE_H_
