// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The bytes are fields one after another, each its length (a size_t of this
// machine) and its content: the code in decimal, the message, then the type
// URL and the value of each payload. The process that reads them runs the
// program that wrote them (a test and the child it forked), so no other
// layout or version is ever read.
#include "test/qemu/guest/status_wire.h"

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

void AppendField(std::string &bytes, std::string_view field) {
  std::array<char, sizeof(size_t)> length{};
  Store(std::span<char>(length), field.size());
  bytes.append(length.begin(), length.end());
  bytes.append(field);
}

// The fields of `bytes`, or none if the last one is cut short.
std::vector<std::string_view> Fields(std::string_view bytes) {
  std::vector<std::string_view> fields;
  while (!bytes.empty()) {
    if (bytes.size() < sizeof(size_t)) {
      fields.clear();
      return fields;
    }
    size_t length = Load<size_t>(bytes);
    bytes.remove_prefix(sizeof(size_t));
    if (length > bytes.size()) {
      fields.clear();
      return fields;
    }
    fields.push_back(bytes.substr(0, length));
    bytes.remove_prefix(length);
  }
  return fields;
}

}  // namespace

std::string SerializeStatus(const absl::Status &status) {
  std::string bytes;
  AppendField(bytes, absl::StrCat(static_cast<int>(status.code())));
  AppendField(bytes, status.message());
  status.ForEachPayload(
      [&bytes](std::string_view type_url, const absl::Cord &value) {
        AppendField(bytes, type_url);
        AppendField(bytes, std::string(value));
      });
  return bytes;
}

absl::StatusOr<absl::Status> ParseStatus(std::string_view bytes) {
  std::vector<std::string_view> fields = Fields(bytes);
  int code = 0;
  if (fields.size() < 2 || fields.size() % 2 != 0 ||
      !absl::SimpleAtoi(fields[0], &code)) {
    return InvalidArgumentErrorBuilder()
           << "The bytes are not a serialized Status";
  }
  absl::Status status(static_cast<absl::StatusCode>(code), fields[1]);
  for (size_t i = 2; i < fields.size(); i += 2) {
    status.SetPayload(fields[i], absl::Cord(fields[i + 1]));
  }
  return status;
}

}  // namespace dcfs
