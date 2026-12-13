// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/written_files.h"

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs {

bool WrittenFiles::Holds(int64_t id) const {
  auto entry = entries_.find(id);
  return entry != entries_.end() && entry->second.has_value();
}

void WrittenFiles::ForEach(absl::FunctionRef<void(int64_t, bool)> each) const {
  for (const auto &[id, fd] : entries_) each(id, fd.has_value());
}

absl::Status WrittenFiles::Hold(int64_t id, FileDescriptor fd) {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " has no entry";
  }
  if (entry->second.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " holds a descriptor";
  }
  if (!HasRoom()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: " << held_
           << " descriptors are held, the cap " << max_held_;
  }
  entry->second = std::move(fd);
  ++held_;
  return absl::OkStatus();
}

std::optional<FileDescriptor> WrittenFiles::Take(int64_t id) {
  auto node = entries_.extract(id);
  if (node.empty()) return std::nullopt;
  if (node.mapped().has_value()) --held_;
  return std::move(node.mapped());
}

void WrittenFiles::Clear() {
  entries_.clear();
  held_ = 0;
}

}  // namespace dcfs
