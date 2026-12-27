// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FILL_FILESYSTEM_H_
#define TEST_QEMU_GUEST_FILL_FILESYSTEM_H_

#include <string>

#include "absl/status/status.h"

namespace dcfs {

// Takes every free block of the filesystem that `directory`, which it makes, is
// on, root's reserve too: by fallocate(2), then a block at a time. The space is
// free again once `directory` is removed.
absl::Status FillFilesystem(const std::string &directory);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FILL_FILESYSTEM_H_
