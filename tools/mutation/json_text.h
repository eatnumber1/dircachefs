// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// JSON as text, for the files that the mutation tester writes.
#ifndef DCFS_TOOLS_MUTATION_JSON_TEXT_H_
#define DCFS_TOOLS_MUTATION_JSON_TEXT_H_

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

// `text` as a JSON string. In a text that is not UTF-8 (the cut end of a log)
// each byte that is not ASCII becomes `?`.
std::string JsonString(std::string_view text);

// An array of the values, each of which is JSON.
std::string JsonArray(std::span<const std::string> values);

std::string JsonStringArray(std::span<const std::string> texts);

class JsonObject {
 public:
  void AddText(std::string_view name, std::string_view value);
  void AddNumber(std::string_view name, int64_t value);
  void AddFlag(std::string_view name, bool value);
  // `value` is JSON.
  void AddJson(std::string_view name, std::string_view value);

  std::string ToString() const;

 private:
  std::vector<std::string> members_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_JSON_TEXT_H_
