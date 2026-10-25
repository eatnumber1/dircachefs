// SPDX-License-Identifier: MIT
#include "test/qemu/cost_trace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/status.h"

namespace dcfs::cost {
namespace {

absl::StatusOr<uint64_t> Value(std::string_view data, size_t offset,
                               size_t size) {
  if ((size != 1 && size != 2 && size != 4 && size != 8) ||
      offset > data.size() || size > data.size() - offset) {
    return InvalidArgumentErrorBuilder() << "invalid raw trace field bounds";
  }
  uint64_t result = 0;
  for (size_t i = 0; i < size; ++i) {
    result |= uint64_t{static_cast<unsigned char>(data[offset + i])} << (8 * i);
  }
  return result;
}

absl::StatusOr<TraceField> Field(const TraceFormat &format,
                                 std::string_view key) {
  auto found = format.fields.find(key);
  if (found == format.fields.end()) {
    return InvalidArgumentErrorBuilder() << "missing raw trace field: " << key;
  }
  return found->second;
}

absl::StatusOr<uint64_t> FieldValue(std::string_view data,
                                    const TraceFormat &format,
                                    std::string_view key) {
  ASSIGN_OR_RETURN(auto field, Field(format, key));
  return Value(data, field.offset, field.size);
}

absl::StatusOr<size_t> FormatNumber(std::string_view text,
                                    std::string_view prefix) {
  size_t start = text.find(prefix);
  if (start == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "missing trace format " << prefix;
  }
  text.remove_prefix(start + prefix.size());
  size_t value = 0;
  if (!absl::SimpleAtoi(
          absl::StripAsciiWhitespace(text.substr(0, text.find(';'))), &value)) {
    return InvalidArgumentErrorBuilder() << "invalid trace format number";
  }
  return value;
}

}  // namespace

absl::StatusOr<TraceFormat> ReadTraceFormat(std::string_view text) {
  // Documentation/trace/events.rst: the kernel supplies offsets and sizes.
  TraceFormat result;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (absl::ConsumePrefix(&line, "name: "))
      result.name = line;
    else if (absl::ConsumePrefix(&line, "ID: ")) {
      if (!absl::SimpleAtoi(line, &result.id)) {
        return InvalidArgumentErrorBuilder() << "invalid trace format ID";
      }
    } else if (absl::ConsumePrefix(&line, "field:")) {
      auto declaration =
          absl::StripAsciiWhitespace(line.substr(0, line.find(';')));
      std::string key(declaration.substr(declaration.rfind(' ') + 1));
      ASSIGN_OR_RETURN(size_t offset, FormatNumber(line, "offset:"));
      ASSIGN_OR_RETURN(size_t size, FormatNumber(line, "size:"));
      result.fields[key] = {.offset = offset, .size = size};
    }
  }
  return result;
}

absl::StatusOr<std::vector<RawEvent>> ReadTracePage(std::string_view page,
                                                    const TraceFormat &header) {
  // Linux v6.18 include/linux/ring_buffer.h (enum ring_buffer_type), and
  // kernel/trace/ring_buffer.c:rb_event_length/rb_event_data. Header-page
  // offsets and sub-buffer size come from events/header_page at runtime.
  ASSIGN_OR_RETURN(uint64_t time, FieldValue(page, header, "timestamp"));
  ASSIGN_OR_RETURN(uint64_t committed, FieldValue(page, header, "commit"));
  ASSIGN_OR_RETURN(auto data, Field(header, "data"));
  if (data.offset > page.size() || data.size > page.size() - data.offset ||
      committed > data.size) {
    return InvalidArgumentErrorBuilder() << "raw trace page bounds/lost events";
  }
  page = page.substr(data.offset, committed);
  std::vector<RawEvent> events;
  size_t pos = 0;
  while (pos < page.size()) {
    ASSIGN_OR_RETURN(uint64_t word, Value(page, pos, 4));
    uint32_t kind = word & 31;
    uint64_t delta = word >> 5;
    if (kind == 29 && delta == 0) break;  // null padding consumes the page tail
    if (kind >= 30) {
      ASSIGN_OR_RETURN(uint64_t high, Value(page, pos + 4, 4));
      uint64_t stamp = delta + (high << 27);
      time = kind == 31 ? stamp : time + stamp;
      pos += 8;
      continue;
    }
    size_t length = kind * 4;
    size_t payload = pos + 4;
    if (kind == 0 || kind == 29) {
      ASSIGN_OR_RETURN(length, Value(page, pos + 4, 4));
      payload += 4;
    }
    size_t end = pos + 4 + length;
    if (end > page.size() || end < payload) {
      return InvalidArgumentErrorBuilder() << "truncated raw trace record";
    }
    if (kind != 29) {
      time += delta;
      events.push_back(
          {.timestamp = time,
           .payload = std::string(page.substr(payload, end - payload))});
    }
    pos = end;
  }
  return events;
}

absl::StatusOr<std::string> CanonicalTrace(
    std::vector<RawEvent> events,
    const absl::flat_hash_map<uint32_t, TraceFormat> &formats) {
  // The instance uses ftrace's global clock. Timestamps order events only;
  // no duration or rate participates in the accounting.
  absl::c_stable_sort(events, [](const RawEvent &a, const RawEvent &b) {
    return a.timestamp < b.timestamp;
  });
  std::string result;
  for (const auto &event : events) {
    // struct trace_entry, the common prefix of every trace event.
    ASSIGN_OR_RETURN(uint64_t id, Value(event.payload, 0, 2));
    auto found = formats.find(id);
    if (found == formats.end()) {
      return InvalidArgumentErrorBuilder() << "unknown raw trace event ID";
    }
    const TraceFormat &format = found->second;
    ASSIGN_OR_RETURN(uint64_t pid,
                     FieldValue(event.payload, format, "common_pid"));
    absl::StrAppend(&result, " task-", pid, " [000] ..... 0: ", format.name,
                    ": ");
    if (format.name == "file_open" || format.name == "bio_queue") {
      absl::StrAppend(&result, "(probe)");
      for (std::string_view key :
           {"dev", "ino", "bytes", "op", "flags", "cgid"}) {
        if (!format.fields.contains(key)) continue;
        ASSIGN_OR_RETURN(uint64_t value,
                         FieldValue(event.payload, format, key));
        absl::StrAppend(&result, " ", key, "=", value);
      }
      if (format.name == "file_open") {
        ASSIGN_OR_RETURN(uint64_t loc,
                         FieldValue(event.payload, format, "name"));
        // __data_loc: low 16 bits are the offset, high 16 the byte length.
        size_t offset = loc & 65535;
        size_t length = loc >> 16;
        if (offset > event.payload.size() || length == 0 ||
            length > event.payload.size() - offset ||
            event.payload[offset + length - 1] != '\0') {
          return InvalidArgumentErrorBuilder() << "invalid raw trace filename";
        }
        absl::StrAppend(
            &result, " name_hex=",
            absl::BytesToHexString(
                std::string_view(event.payload).substr(offset, length - 1)));
      }
    } else {
      ASSIGN_OR_RETURN(uint64_t dev, FieldValue(event.payload, format, "dev"));
      ASSIGN_OR_RETURN(uint64_t ino, FieldValue(event.payload, format, "ino"));
      // include/linux/kdev_t.h: MINORBITS=20.
      absl::StrAppend(&result, "dev ", dev >> 20, ",", dev & ((1U << 20) - 1),
                      " ino ", ino);
    }
    absl::StrAppend(&result, "\n");
  }
  return result;
}

}  // namespace dcfs::cost
