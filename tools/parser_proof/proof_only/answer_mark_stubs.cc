// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An AnswerMark (dcfs/change_clock.cc) that knows its files and leaves its
// clock as it is, for a proof none of whose checks reads the clock: a mark may
// be of more files than a table of small_table_stub.cc has room for. The files
// are in the order they were given in, as crux cannot sort a list whose length
// depends on the path.
#include <cstdint>
#include <span>

#include "absl/algorithm/container.h"
#include "dcfs/change_clock.h"

namespace dcfs {

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class says
// what they are.
void ChangeClock::Begin(int64_t /*id*/) {}
void ChangeClock::End(int64_t /*id*/) {}
// NOLINTEND(readability-convert-member-functions-to-static)

AnswerMark::AnswerMark(ChangeClock &answers, std::span<const int64_t> ids)
    : answers_(&answers), ids_(ids.begin(), ids.end()) {}

bool AnswerMark::Names(int64_t id) const {
  // (libc++'s find of a number looks at two at a time, which ends crux.)
  return absl::c_any_of(ids_, [id](int64_t each) { return each == id; });
}

}  // namespace dcfs
