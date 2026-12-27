// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/json_text.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "simdjson.h"

namespace dcfs {

std::string JsonString(std::string_view text) {
  bool valid = simdjson::validate_utf8(text);
  std::string out = "\"";
  for (char c : text) {
    auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      absl::StrAppend(&out, "\\", std::string_view(&c, 1));
    } else if (c == '\n') {
      absl::StrAppend(&out, "\\n");
    } else if (absl::ascii_iscntrl(byte)) {
      absl::StrAppendFormat(&out, "\\u%04x", byte);
    } else if (!valid && !absl::ascii_isascii(byte)) {
      out.push_back('?');
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

std::string JsonArray(std::span<const std::string> values) {
  return absl::StrCat("[", absl::StrJoin(values, ",\n"), "]");
}

std::string JsonStringArray(std::span<const std::string> texts) {
  std::vector<std::string> values;
  values.reserve(texts.size());
  for (const std::string &text : texts) values.push_back(JsonString(text));
  return absl::StrCat("[", absl::StrJoin(values, ", "), "]");
}

void JsonObject::AddText(std::string_view name, std::string_view value) {
  AddJson(name, JsonString(value));
}

void JsonObject::AddNumber(std::string_view name, int64_t value) {
  AddJson(name, absl::StrCat(value));
}

void JsonObject::AddFlag(std::string_view name, bool value) {
  AddJson(name, value ? "true" : "false");
}

void JsonObject::AddJson(std::string_view name, std::string_view value) {
  members_.push_back(absl::StrCat(JsonString(name), ": ", value));
}

std::string JsonObject::ToString() const {
  return absl::StrCat("{", absl::StrJoin(members_, ", "), "}");
}

}  // namespace dcfs
