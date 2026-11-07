// SPDX-License-Identifier: MIT
#include "test/qemu/flight_filter_eval.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace dcfs::testonly {
namespace {

// A recursive-descent evaluator over the filter text.
class Evaluator {
 public:
  Evaluator(std::string_view text, const SwitchFields &event)
      : text_(text), event_(event) {}

  absl::StatusOr<bool> Run() {
    absl::StatusOr<bool> value = Or();
    if (!value.ok()) return value;
    SkipSpace();
    if (pos_ != text_.size()) return Error("text after the filter");
    return value;
  }

 private:
  absl::Status Error(std::string_view what) const {
    return absl::InvalidArgumentError(
        absl::StrCat("filter \"", text_, "\": ", what, " at ", pos_));
  }

  void SkipSpace() {
    while (pos_ < text_.size() && absl::ascii_isspace(text_[pos_])) ++pos_;
  }

  bool Eat(std::string_view token) {
    SkipSpace();
    if (!text_.substr(pos_).starts_with(token)) return false;
    pos_ += token.size();
    return true;
  }

  absl::StatusOr<bool> Or() {
    absl::StatusOr<bool> value = And();
    if (!value.ok()) return value;
    bool result = *value;
    while (Eat("||")) {
      absl::StatusOr<bool> rhs = And();
      if (!rhs.ok()) return rhs;
      result = result || *rhs;
    }
    return result;
  }

  absl::StatusOr<bool> And() {
    absl::StatusOr<bool> value = Term();
    if (!value.ok()) return value;
    bool result = *value;
    while (Eat("&&")) {
      absl::StatusOr<bool> rhs = Term();
      if (!rhs.ok()) return rhs;
      result = result && *rhs;
    }
    return result;
  }

  absl::StatusOr<bool> Term() {
    if (Eat("(")) {
      absl::StatusOr<bool> inner = Or();
      if (!inner.ok()) return inner;
      if (!Eat(")")) return Error("expected )");
      return inner;
    }
    SkipSpace();
    size_t start = pos_;
    while (pos_ < text_.size() &&
           (absl::ascii_isalnum(text_[pos_]) || text_[pos_] == '_')) {
      ++pos_;
    }
    std::string_view field = text_.substr(start, pos_ - start);
    bool equal = false;
    if (Eat("==")) {
      equal = true;
    } else if (!Eat("!=")) {
      return Error("expected == or !=");
    }
    SkipSpace();
    bool matches = false;
    if (field == "prev_pid" || field == "next_pid") {
      size_t number_start = pos_;
      while (pos_ < text_.size() && absl::ascii_isdigit(text_[pos_])) ++pos_;
      int64_t number = 0;
      if (!absl::SimpleAtoi(text_.substr(number_start, pos_ - number_start),
                            &number)) {
        return Error("expected a number");
      }
      matches = (field == "prev_pid" ? event_.prev_pid : event_.next_pid) ==
                number;
    } else if (field == "prev_comm" || field == "next_comm") {
      if (!Eat("\"")) return Error("expected a quoted string");
      size_t end = text_.find('"', pos_);
      if (end == std::string_view::npos) return Error("unterminated string");
      std::string_view value = text_.substr(pos_, end - pos_);
      pos_ = end + 1;
      matches = (field == "prev_comm" ? event_.prev_comm : event_.next_comm) ==
                value;
    } else {
      return Error(absl::StrCat("unknown field ", field));
    }
    return matches == equal;
  }

  std::string_view text_;
  const SwitchFields &event_;
  size_t pos_ = 0;
};

}  // namespace

absl::StatusOr<bool> FilterAdmits(std::string_view filter,
                                  const SwitchFields &event) {
  return Evaluator(filter, event).Run();
}

}  // namespace dcfs::testonly
