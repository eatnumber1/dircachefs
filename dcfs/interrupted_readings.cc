// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/interrupted_readings.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"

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

void InterruptedReadings::Leave(int64_t dir, DirectoryNames names) {
  Drop(dir);
  waiting_.push_back({.dir = dir, .names = std::move(names)});
  KeepWithinBound();
}

std::optional<DirectoryNames> InterruptedReadings::Take(int64_t dir) {
  auto it = Find(dir);
  if (it == waiting_.end()) return std::nullopt;
  std::optional<DirectoryNames> names = std::move(it->names);
  waiting_.erase(it);
  return names;
}

std::optional<int64_t> InterruptedReadings::EpochOf(int64_t dir) const {
  auto it = absl::c_find_if(
      waiting_, [dir](const Waiting &waiting) { return waiting.dir == dir; });
  if (it == waiting_.end()) return std::nullopt;
  return it->names.epoch();
}

void InterruptedReadings::Changed(int64_t dir, std::string_view name) {
  auto it = Find(dir);
  if (it == waiting_.end()) return;
  it->names.AddChanged(name);
  if (it->names.changed_bytes() > most_bytes_) waiting_.erase(it);
  KeepWithinBound();
}

void InterruptedReadings::Drop(int64_t dir) {
  if (auto it = Find(dir); it != waiting_.end()) waiting_.erase(it);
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
