// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every way a run can go: a test's fakes ask it what happens next, and the test
// runs once for each answer to each question, until Next says there is no
// other.
//
//   Choices choices;
//   do {
//     Run(choices);
//   } while (choices.Next());
#ifndef DCFS_TESTONLY_CHOICES_H_
#define DCFS_TESTONLY_CHOICES_H_

#include <cstddef>
#include <string>
#include <vector>

namespace dcfs {

class Choices {
 public:
  // A number below `count`, which is at least 1. What a run asks may depend on
  // what it was answered, and on nothing else.
  size_t Below(size_t count);
  bool Either() { return Below(2) != 0; }
  template <typename T>
  T Of(const std::vector<T> &values) {
    return values[Below(values.size())];
  }

  // Goes on to the run that differs in its last answers: false after the last.
  bool Next();

  // This run's answers, in the order they were given.
  std::string ToString() const;

 private:
  struct Choice {
    size_t answer = 0;
    size_t count = 0;
  };
  std::vector<Choice> choices_;
  size_t asked_ = 0;
};

}  // namespace dcfs

#endif  // DCFS_TESTONLY_CHOICES_H_
