// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_filter_eval.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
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
    ASSIGN_OR_RETURN(bool value, Or());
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
    ASSIGN_OR_RETURN(bool result, And());
    while (Eat("||")) {
      ASSIGN_OR_RETURN(bool rhs, And());
      result = result || rhs;
    }
    return result;
  }

  absl::StatusOr<bool> And() {
    ASSIGN_OR_RETURN(bool result, Term());
    while (Eat("&&")) {
      ASSIGN_OR_RETURN(bool rhs, Term());
      result = result && rhs;
    }
    return result;
  }

  absl::StatusOr<bool> Term() {
    if (Eat("(")) {
      ASSIGN_OR_RETURN(bool inner, Or());
      if (!Eat(")")) return Error("expected )");
      return inner;
    }
    return Comparison();
  }

  // `field == value` or `field != value`.
  absl::StatusOr<bool> Comparison() {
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
    absl::StatusOr<bool> matches = Matches(field);
    if (!matches.ok()) return matches;
    return *matches == equal;
  }

  // Whether the value that follows, for `field`, is the event's.
  absl::StatusOr<bool> Matches(std::string_view field) {
    if (field == "prev_pid" || field == "next_pid") {
      return PidMatches(field == "prev_pid" ? event_.prev_pid
                                            : event_.next_pid);
    }
    if (field == "prev_comm" || field == "next_comm") {
      return CommMatches(field == "prev_comm" ? event_.prev_comm
                                              : event_.next_comm);
    }
    return Error(absl::StrCat("unknown field ", field));
  }

  // Whether the number that follows is `pid`.
  absl::StatusOr<bool> PidMatches(int64_t pid) {
    size_t number_start = pos_;
    while (pos_ < text_.size() && absl::ascii_isdigit(text_[pos_])) ++pos_;
    int64_t number = 0;
    if (!absl::SimpleAtoi(text_.substr(number_start, pos_ - number_start),
                          &number)) {
      return Error("expected a number");
    }
    return pid == number;
  }

  // Whether the quoted string that follows is `comm`.
  absl::StatusOr<bool> CommMatches(std::string_view comm) {
    if (!Eat("\"")) return Error("expected a quoted string");
    size_t end = text_.find('"', pos_);
    if (end == std::string_view::npos) return Error("unterminated string");
    std::string_view value = text_.substr(pos_, end - pos_);
    pos_ = end + 1;
    return comm == value;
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
