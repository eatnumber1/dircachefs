// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_TEXT_FILES_H_
#define DCFS_TOOLS_TEXT_FILES_H_

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

absl::StatusOr<std::string> ReadTextFile(std::string_view path);

// Whether what the file held stays, before the new text.
enum class OldText { kReplaced, kKept };

// Writes `text` to the file `path`, made (0644) if it is not there.
absl::Status WriteTextFile(std::string_view path, std::string_view text,
                           OldText old_text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_TEXT_FILES_H_
