// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/written_files.h"

#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/types/optional_ref.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs {

WrittenFiles::StoreFields WrittenFiles::StoreFields::Of(
    const struct statx &stx) {
  return {.size = stx.stx_size,
          .blocks = stx.stx_blocks,
          .mtime = stx.stx_mtime,
          .ctime = stx.stx_ctime};
}

bool operator==(const WrittenFiles::StoreFields &a,
                const WrittenFiles::StoreFields &b) {
  return a.size == b.size && a.blocks == b.blocks &&
         a.mtime.tv_sec == b.mtime.tv_sec &&
         a.mtime.tv_nsec == b.mtime.tv_nsec &&
         a.ctime.tv_sec == b.ctime.tv_sec && a.ctime.tv_nsec == b.ctime.tv_nsec;
}

bool WrittenFiles::Holds(int64_t id) const {
  auto entry = entries_.find(id);
  return entry != entries_.end() && entry->second.fd.has_value();
}

absl::optional_ref<const FileDescriptor> WrittenFiles::HeldOf(
    int64_t id) const {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) return std::nullopt;
  return entry->second.fd;
}

void WrittenFiles::ForEach(absl::FunctionRef<void(int64_t, bool)> each) const {
  for (const auto &[id, entry] : entries_) each(id, entry.fd.has_value());
}

absl::Status WrittenFiles::NoteReleased(int64_t id, const StoreFields &fields) {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::NoteReleased: inode " << id << " has no entry";
  }
  entry->second.released = fields;
  return absl::OkStatus();
}

std::optional<WrittenFiles::StoreFields> WrittenFiles::ReleasedOf(
    int64_t id) const {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) return std::nullopt;
  return entry->second.released;
}

absl::Status WrittenFiles::Hold(int64_t id, FileDescriptor fd) {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " has no entry";
  }
  if (entry->second.fd.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " holds a descriptor";
  }
  if (!HasRoom()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: " << held_
           << " descriptors are held, the cap " << max_held_;
  }
  entry->second.fd = std::move(fd);
  ++held_;
  return absl::OkStatus();
}

std::optional<FileDescriptor> WrittenFiles::Take(int64_t id) {
  auto node = entries_.extract(id);
  if (node.empty()) return std::nullopt;
  if (node.mapped().fd.has_value()) --held_;
  return std::move(node.mapped().fd);
}

void WrittenFiles::Clear() {
  entries_.clear();
  held_ = 0;
}

}  // namespace dcfs
