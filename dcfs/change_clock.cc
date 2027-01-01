// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/change_clock.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"

namespace dcfs {

// A prune only makes fills that are running right now skip caching, and a sync
// point running now keep every row.
void ChangeClock::Move(int64_t id) {
  if (touched.size() >= max_touched && !touched.contains(id)) {
    touched.clear();
    floor = ++seq;
  }
  touched[id] = ++seq;
}

void ChangeClock::Begin(int64_t id) {
  Move(id);
  ++inflight[id];
}

void ChangeClock::End(int64_t id) {
  auto it = inflight.find(id);
  if (it != inflight.end() && --it->second <= 0) inflight.erase(it);
  Move(id);
}

void ChangeClock::BeginAll() {
  ++all_inflight;
  ++seq;
}

void ChangeClock::EndAll() {
  --all_inflight;
  floor = ++seq;
}

bool ChangeClock::UnchangedSince(int64_t id, uint64_t since) const {
  if (since < floor || all_inflight != 0) return false;
  if (inflight.contains(id)) return false;
  auto it = touched.find(id);
  return it == touched.end() || it->second <= since;
}

AnswerMark::AnswerMark(ChangeClock &answers, std::span<const int64_t> ids)
    : answers_(&answers), ids_(ids.begin(), ids.end()) {
  // One id is in order, and most marks are of one.
  if (ids_.size() > 1) {
    absl::c_sort(ids_);
    ids_.erase(std::ranges::unique(ids_).begin(), ids_.end());
  }
  for (int64_t id : ids_) answers_->Begin(id);
}

AnswerMark::AnswerMark(AnswerMark &&other) noexcept
    : answers_(other.answers_), ids_(std::move(other.ids_)) {
  other.ids_.clear();
}

AnswerMark::~AnswerMark() {
  for (int64_t id : ids_) answers_->End(id);
}

bool AnswerMark::Names(int64_t id) const {
  return absl::c_binary_search(ids_, id);
}

void AnswerMark::ExpectNames(int64_t id) const {
  LOG_IF(ERROR, !Names(id))
      << "a set of inode " << id << " changes with no mark of it";
}

}  // namespace dcfs
