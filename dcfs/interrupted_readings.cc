// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/interrupted_readings.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"

namespace dcfs {

void DirectoryNames::AddPart(std::vector<uint64_t> part) {
  bytes_ += part.size() * sizeof(uint64_t);
  parts_.push_back(std::move(part));
}

void DirectoryNames::AddChanged(std::string_view name) {
  if (changed_.emplace(name).second) {
    changed_bytes_ += sizeof(std::string) + name.size();
  }
}

std::vector<InterruptedReadings::Waiting>::iterator InterruptedReadings::Find(
    int64_t dir) {
  return absl::c_find_if(
      waiting_, [dir](const Waiting &waiting) { return waiting.dir == dir; });
}

void InterruptedReadings::EndUse::operator()(
    DirectoryNames *absl_nonnull names) const {
  std::unique_ptr<DirectoryNames> owned(names);
  std::erase_if(readings_->in_use_,
                [names](const Used &used) { return used.names == names; });
}

absl_nonnull InterruptedReadings::InUse InterruptedReadings::Begin(
    int64_t dir, DirectoryNames names) {
  auto begun = std::make_unique<DirectoryNames>(std::move(names));
  in_use_.push_back({.dir = dir, .names = begun.get()});
  return {begun.release(), EndUse(*this)};
}

absl_nullable InterruptedReadings::InUse InterruptedReadings::Take(
    int64_t dir) {
  auto it = Find(dir);
  if (it == waiting_.end()) return {nullptr, EndUse(*this)};
  DirectoryNames names = std::move(it->names);
  waiting_.erase(it);
  return Begin(dir, std::move(names));
}

void InterruptedReadings::Leave(int64_t dir, absl_nonnull InUse names) {
  if (names->is_dropped()) return;
  if (auto it = Find(dir); it != waiting_.end()) waiting_.erase(it);
  waiting_.push_back({.dir = dir, .names = std::move(*names)});
  KeepWithinBound();
}

std::optional<int64_t> InterruptedReadings::EpochOf(int64_t dir) const {
  auto it = absl::c_find_if(
      waiting_, [dir](const Waiting &waiting) { return waiting.dir == dir; });
  if (it == waiting_.end()) return std::nullopt;
  return it->names.epoch();
}

void InterruptedReadings::Changed(int64_t dir, std::string_view name) {
  for (const Used &used : in_use_) {
    if (used.dir != dir || used.names->is_dropped()) continue;
    used.names->AddChanged(name);
    if (used.names->changed_bytes() > most_bytes_) used.names->MarkDropped();
  }
  auto it = Find(dir);
  if (it == waiting_.end()) return;
  it->names.AddChanged(name);
  if (it->names.changed_bytes() > most_bytes_) waiting_.erase(it);
  KeepWithinBound();
}

void InterruptedReadings::Drop(int64_t dir) {
  if (auto it = Find(dir); it != waiting_.end()) waiting_.erase(it);
  for (const Used &used : in_use_) {
    if (used.dir == dir) used.names->MarkDropped();
  }
}

void InterruptedReadings::KeepWithinBound() {
  size_t bytes = 0;
  for (const Waiting &waiting : waiting_) {
    bytes += kBytesEach + waiting.names.bytes() + waiting.names.changed_bytes();
  }
  while (waiting_.size() > 1 && bytes > most_bytes_) {
    const DirectoryNames &oldest = waiting_.front().names;
    bytes -= kBytesEach + oldest.bytes() + oldest.changed_bytes();
    waiting_.erase(waiting_.begin());
  }
}

}  // namespace dcfs
