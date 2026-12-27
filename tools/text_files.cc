// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/text_files.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"

namespace dcfs {

absl::StatusOr<std::string> ReadTextFile(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(path, O_RDONLY | O_CLOEXEC));
  return ReadAll(file);
}

absl::Status WriteTextFile(std::string_view path, std::string_view text,
                           OldText old_text) {
  constexpr mode_t kMode = 0644;
  int start = old_text == OldText::kKept ? O_APPEND : O_TRUNC;
  ASSIGN_OR_RETURN(
      FileDescriptor file,
      syscalls::open(path, O_WRONLY | O_CREAT | O_CLOEXEC | start, kMode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t written,
                     BackingWrite(file, text.data(), text.size()));
    text.remove_prefix(written);
  }
  return absl::OkStatus();
}

}  // namespace dcfs
