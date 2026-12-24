// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_filter_eval.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace dcfs {
namespace {

// An evaluator over the filter text. Parentheses open a level on a stack, so
// a filter nested as deep as its text allows takes no more call depth.
class Evaluator {
 public:
  Evaluator(std::string_view text, const SwitchFields &event)
      : text_(text), event_(event) {}

  absl::StatusOr<bool> Run() {
    levels_.emplace_back();
    bool more = true;
    while (more) {
      while (Eat("(")) levels_.emplace_back();
      ASSIGN_OR_RETURN(bool value, Comparison());
      ASSIGN_OR_RETURN(more, EndTerm(value));
    }
    SkipSpace();
    if (pos_ != text_.size()) return Error("text after the filter");
    return levels_.front().Value();
  }

 private:
  // The terms read so far inside one pair of parentheses (or outside all):
  // `&&` binds tighter than `||`, so the terms joined by `&&` since the last
  // `||` are the group, and the groups before it are the total.
  struct Level {
    bool total = false;
    bool group = true;

    void And(bool term) { group = group && term; }
    void Or() {
      total = total || group;
      group = true;
    }
    bool Value() const { return total || group; }
  };

  absl::Status Error(std::string_view what) const {
    return absl::InvalidArgumentError(
        absl::StrCat("filter \"", text_, "\": ", what, " at ", pos_));
  }

  void SkipSpace() {
    while (pos_ < text_.size() &&
           absl::ascii_isspace(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
  }

  bool Eat(std::string_view token) {
    SkipSpace();
    if (!text_.substr(pos_).starts_with(token)) return false;
    pos_ += token.size();
    return true;
  }

  // Folds the term `value` into the innermost level, and closes the levels
  // whose `)` follows, each one a term of the level around it. Returns
  // whether an operand follows (after `&&` or `||`).
  absl::StatusOr<bool> EndTerm(bool value) {
    while (true) {
      levels_.back().And(value);
      if (Eat("&&")) return true;
      if (Eat("||")) {
        levels_.back().Or();
        return true;
      }
      if (levels_.size() == 1) return false;
      if (!Eat(")")) return Error("expected )");
      value = levels_.back().Value();
      levels_.pop_back();
    }
  }

  // `field == value` or `field != value`.
  absl::StatusOr<bool> Comparison() {
    SkipSpace();
    size_t start = pos_;
    while (pos_ < text_.size() &&
           (absl::ascii_isalnum(static_cast<unsigned char>(text_[pos_])) ||
            text_[pos_] == '_')) {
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
    if (!matches.ok()) return matches.status();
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
    while (pos_ < text_.size() &&
           absl::ascii_isdigit(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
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
  std::vector<Level> levels_;
};

}  // namespace

absl::StatusOr<bool> FilterAdmits(std::string_view filter,
                                  const SwitchFields &event) {
  return Evaluator(filter, event).Run();
}

}  // namespace dcfs
