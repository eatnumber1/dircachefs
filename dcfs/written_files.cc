// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/written_files.h"

#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/change_clock.h"

namespace dcfs {

WrittenFiles::StoreFields WrittenFiles::StoreFields::Of(
    const struct statx &stx) {
  return {.mode = stx.stx_mode,
          .size = stx.stx_size,
          .blocks = stx.stx_blocks,
          .atime = stx.stx_atime,
          .mtime = stx.stx_mtime,
          .ctime = stx.stx_ctime};
}

bool operator==(const WrittenFiles::StoreFields &a,
                const WrittenFiles::StoreFields &b) {
  return a.mode == b.mode && a.size == b.size && a.blocks == b.blocks &&
         a.atime.tv_sec == b.atime.tv_sec &&
         a.atime.tv_nsec == b.atime.tv_nsec &&
         a.mtime.tv_sec == b.mtime.tv_sec &&
         a.mtime.tv_nsec == b.mtime.tv_nsec &&
         a.ctime.tv_sec == b.ctime.tv_sec && a.ctime.tv_nsec == b.ctime.tv_nsec;
}

void WrittenFiles::Add(const AnswerMark &mark, int64_t id) {
  mark.ExpectNames(id);
  entries_[id].released.reset();
}

void WrittenFiles::NoteReleased(int64_t id, const StoreFields &fields) {
  auto entry = entries_.find(id);
  if (entry != entries_.end()) entry->second.released = fields;
}

std::optional<WrittenFiles::StoreFields> WrittenFiles::ReleasedOf(
    int64_t id) const {
  auto entry = entries_.find(id);
  if (entry == entries_.end()) return std::nullopt;
  return entry->second.released;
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

absl::Status WrittenFiles::Hold(const AnswerMark &mark, int64_t id,
                                FileDescriptor fd) {
  mark.ExpectNames(id);
  auto entry = entries_.find(id);
  if (entry == entries_.end()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " has no entry";
  }
  if (entry->second.fd.has_value()) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " holds a descriptor";
  }
  if (LostAName(id)) {
    return FailedPreconditionErrorBuilder()
           << "WrittenFiles::Hold: inode " << id << " has lost a name";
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

void WrittenFiles::LoseName(int64_t id) {
  lost_a_name_.insert(id);
  if (!Holds(id)) return;
  entries_.at(id).fd.reset();
  --held_;
}

std::optional<FileDescriptor> WrittenFiles::Take(const AnswerMark &mark,
                                                 int64_t id) {
  mark.ExpectNames(id);
  lost_a_name_.erase(id);
  auto node = entries_.extract(id);
  if (node.empty()) return std::nullopt;
  if (node.mapped().fd.has_value()) --held_;
  return std::move(node.mapped().fd);
}

void WrittenFiles::Clear(const AnswerMark &mark) {
  ForEach([&](int64_t id, bool /*holds*/) { mark.ExpectNames(id); });
  entries_.clear();
  lost_a_name_.clear();
  held_ = 0;
}

}  // namespace dcfs
