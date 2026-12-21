// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/life_lines.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

std::string JsonStr(std::string_view s) {
  // Control characters are escaped: RFC 8259 section 7 requires the escapes
  // below 0x20, and DEL (ascii(7)) is a control character too.
  constexpr unsigned char kFirstPrintable = 0x20;  // ascii(7): the space
  constexpr unsigned char kDelete = 0x7f;          // ascii(7): DEL
  std::string out = "\"";
  for (char c : s) {
    auto u = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (u < kFirstPrintable || u == kDelete) {
      // "\uXXXX" (RFC 8259 section 7).
      absl::StrAppendFormat(&out, "\\u%04x", u);
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

std::string_view JsonBool(bool b) { return b ? "true" : "false"; }

namespace {

std::string_view WrittenName(Lifetime::Written written) {
  switch (written) {
    case Lifetime::Written::kNo:
      return "no";
    case Lifetime::Written::kNoFd:
      return "nofd";
    case Lifetime::Written::kHeld:
      return "held";
  }
  return "?";
}

}  // namespace

std::string KeptJson(const Lifetime &kept) {
  return absl::StrCat(
      "\"lk\":", kept.lookups, ",\"rec\":", JsonBool(kept.removed),
      ",\"wr\":", JsonStr(WrittenName(kept.written)), ",\"refs\":", kept.refs);
}

std::string LifeRowJson(bool row, bool nl0) {
  return absl::StrCat(R"("row":)", JsonBool(row), R"(,"nl0":)",
                      JsonBool(row && nl0));
}

LifeEvent LifeStepEvent(LifetimeStep step, uint64_t arg, std::string_view via) {
  switch (step) {
    case LifetimeStep::kLookup:
      return {.ev = "lookup",
              .fields = absl::StrCat(",\"via\":", JsonStr(via))};
    case LifetimeStep::kCreated:
      return {.ev = "create",
              .fields = absl::StrCat(",\"w\":", JsonBool(arg != 0))};
    case LifetimeStep::kTmpfile:
      return {.ev = "tmpfile", .fields = ""};
    case LifetimeStep::kOpened:
      return {.ev = "open",
              .fields = absl::StrCat(",\"w\":", JsonBool(arg != 0))};
    case LifetimeStep::kReleased:
      return {.ev = "release",
              .fields = absl::StrCat(",\"w\":", JsonBool(arg != 0))};
    case LifetimeStep::kForgot:
    case LifetimeStep::kForgotInBatch:
      return {.ev = "forget",
              .fields =
                  absl::StrCat(",\"n\":", arg, ",\"batch\":",
                               JsonBool(step == LifetimeStep::kForgotInBatch))};
    case LifetimeStep::kRemoved:
      return {.ev = "removed",
              .fields = absl::StrCat(",\"held\":", JsonBool(arg != 0))};
    case LifetimeStep::kProbed:
      return {.ev = "probe",
              .fields = absl::StrCat(",\"gone\":", JsonBool(arg != 0))};
  }
  return {.ev = "?", .fields = ""};
}

std::string LifeLineText(std::string_view trace, Ino id, int64_t i,
                         std::string_view cause, std::string_view ev,
                         std::string_view fields) {
  return absl::StrCat("DCFS-LIFE ", trace, " ", id, " {\"i\":", i,
                      ",\"c\":", JsonStr(cause), ",\"ev\":", JsonStr(ev),
                      fields, "}\n");
}

}  // namespace dcfs
