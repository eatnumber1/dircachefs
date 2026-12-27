// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An absl::StatusOr as it lies in memory, for the stubs that answer with one:
// its status is any, and its value is there whatever that is, so that crux
// needs no two shapes of one object.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_RAW_ANSWER_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_RAW_ANSWER_H_

#include <cstdint>
#include <utility>

#include "absl/status/status.h"

namespace dcfs {

// A status's code as it lies in memory (absl/status/status.h).
constexpr uintptr_t Inlined(int code) {
  return (static_cast<uintptr_t>(code) << 2) + 1;
}

// `status` as it lies there: with all that it says, whatever its stubs put into
// it. (NoMessage of the stubs leaves an error in place, with no text.)
inline uintptr_t Inlined(const absl::Status &status) {
  static_assert(sizeof(status) == sizeof(uintptr_t));
  return *reinterpret_cast<const uintptr_t *>(&status);
}

// absl::StatusOr<T>. (Its destructor makes it one that a function returns in
// memory; the value is left to whoever the StatusOr is handed to.)
template <typename T>
struct Raw {
  Raw(uintptr_t the_status, T the_value)
      : status(the_status), value(std::move(the_value)) {}
  Raw(const Raw &) = delete;
  Raw &operator=(const Raw &) = delete;
  Raw(Raw &&) = delete;
  Raw &operator=(Raw &&) = delete;
  ~Raw() {}
  uintptr_t status;
  union {
    T value;
  };
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_RAW_ANSWER_H_
