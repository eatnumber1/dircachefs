// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An object's mode, owner and xattrs, for the tests that compare them.
#ifndef TEST_QEMU_GUEST_SHOWN_XATTRS_H_
#define TEST_QEMU_GUEST_SHOWN_XATTRS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The value of xattr `name` of `path`.
absl::StatusOr<std::vector<uint8_t>> XattrOf(std::string_view path,
                                             std::string_view name);

// The names of `path`'s xattrs, sorted.
absl::StatusOr<std::vector<std::string>> XattrNamesOf(std::string_view path);

// A line with the mode and the owner of `path`, and one for each xattr it
// lists, sorted, with its value in hexadecimal or the name of the error that
// reading it gives.
absl::StatusOr<std::string> ShownXattrs(std::string_view path);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SHOWN_XATTRS_H_
