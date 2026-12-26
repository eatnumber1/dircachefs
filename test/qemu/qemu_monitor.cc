// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/qemu_monitor.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// What the monitor prints when it is ready for a command.
constexpr std::string_view kPrompt = "(qemu) ";

// The device name `info virtio` gives a virtio-blk disk.
constexpr std::string_view kBlockName = "virtio-blk";

// The vring indexes wrap at 16 bits.
constexpr uint32_t kIndexMask = 0xffff;

// " [" and the name after it.
constexpr size_t kBracketOffset = 2;

constexpr size_t kReadBytes = 65536;

// Reads from `monitor` until what has come ends with the prompt. Unavailable
// if the monitor closes first: QEMU's end.
absl::StatusOr<std::string> ReadReply(const FileDescriptor &monitor) {
  std::string reply;
  while (!absl::EndsWith(reply, kPrompt)) {
    absl::StatusOr<std::string> chunk = ReadAvailable(monitor);
    if (!chunk.ok()) return chunk.status();
    if (chunk->empty()) return absl::UnavailableError("the monitor closed");
    reply.append(*chunk);
  }
  return reply;
}

// Sends `command` and returns what it printed.
absl::StatusOr<std::string> Ask(const FileDescriptor &monitor,
                                std::string_view command) {
  std::string line = absl::StrCat(command, "\n");
  absl::StatusOr<size_t> sent =
      syscalls::send(monitor, line.data(), line.size(), MSG_NOSIGNAL);
  if (!sent.ok()) {
    // QEMU has ended: the peer is gone, as the end of file would say.
    int error = StatusToErrno(sent.status());
    if (error == EPIPE || error == ECONNRESET) {
      return absl::UnavailableError("the monitor closed");
    }
    return sent.status();
  }
  absl::StatusOr<std::string> reply = ReadReply(monitor);
  if (!reply.ok()) return reply.status();
  return HmpOutput(*reply);
}

// The `key: value` lines of `output`.
absl::btree_map<std::string, std::string, std::less<>> Fields(
    std::string_view output) {
  absl::btree_map<std::string, std::string, std::less<>> fields;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    fields.emplace(
        std::string(absl::StripAsciiWhitespace(line.substr(0, colon))),
        std::string(absl::StripAsciiWhitespace(line.substr(colon + 1))));
  }
  return fields;
}

// The status of a step that failed: the end of QEMU (the monitor closed) is
// no error and is a line of `text`; another failure is the status.
absl::Status Closed(const absl::Status &failed, std::string &text) {
  if (!absl::IsUnavailable(failed)) return failed;
  absl::StrAppend(&text, kStatePrefix, " monitor closed: QEMU ended\n");
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::string> ReadAvailable(const FileDescriptor &fd) {
  std::string chunk(kReadBytes, '\0');
  absl::StatusOr<size_t> got = BackingRead(fd, chunk.data(), kReadBytes);
  if (!got.ok()) return got.status();
  chunk.resize(*got);
  return chunk;
}

std::string HmpOutput(std::string_view reply) {
  size_t echo_end = reply.find("\r\n");
  std::string_view body =
      echo_end == std::string_view::npos ? reply : reply.substr(echo_end + 2);
  if (absl::EndsWith(body, kPrompt)) body.remove_suffix(kPrompt.size());
  return absl::StrReplaceAll(body, {{"\r", ""}});
}

std::vector<VirtioDevice> ParseVirtioDevices(std::string_view output) {
  std::vector<VirtioDevice> devices;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    size_t open = line.rfind(" [");
    if (!absl::StartsWith(line, "/") || open == std::string_view::npos ||
        !absl::EndsWith(line, "]")) {
      continue;
    }
    size_t name_start = open + kBracketOffset;
    devices.push_back({.path = std::string(line.substr(0, open)),
                       .name = std::string(line.substr(
                           name_start, line.size() - name_start - 1))});
  }
  return devices;
}

std::string FormatQueueStatus(std::string_view path, int queue,
                              std::string_view output) {
  std::string head = absl::StrCat(kStatePrefix, " queue ", path, " ", queue);
  auto fields = Fields(output);
  if (absl::StartsWith(output, "Error:") || !fields.contains("used_idx")) {
    return absl::StrCat(head, ": ", absl::StripAsciiWhitespace(output), "\n");
  }
  std::string line = absl::StrCat(head, ":");
  for (std::string_view key : {"last_avail_idx", "used_idx", "shadow_avail_idx",
                               "signalled_used", "inuse"}) {
    absl::StrAppend(&line, " ", key, "=",
                    fields.contains(key) ? fields.find(key)->second : "?");
  }
  uint32_t last_avail = 0;
  uint32_t used = 0;
  if (fields.contains("last_avail_idx") &&
      absl::SimpleAtoi(fields.find("last_avail_idx")->second, &last_avail) &&
      absl::SimpleAtoi(fields.find("used_idx")->second, &used)) {
    absl::StrAppend(&line,
                    " taken_not_completed=", (last_avail - used) & kIndexMask);
  }
  return absl::StrCat(line, "\n");
}

std::string PrefixLines(std::string_view what, std::string_view output) {
  std::string text;
  for (std::string_view line : absl::StrSplit(output, '\n')) {
    if (absl::StripAsciiWhitespace(line).empty()) continue;
    absl::StrAppend(&text, kStatePrefix, " ", what, ": ", line, "\n");
  }
  return text;
}

absl::Status QueryQemuState(const FileDescriptor &monitor, std::string &text) {
  // The banner QEMU sent when the monitor opened.
  absl::StatusOr<std::string> banner = ReadReply(monitor);
  if (!banner.ok()) return Closed(banner.status(), text);
  absl::StrAppend(
      &text, PrefixLines("monitor", absl::StrReplaceAll(
                                        std::string_view(*banner).substr(
                                            0, banner->size() - kPrompt.size()),
                                        {{"\r", ""}})));
  absl::StatusOr<std::string> listing = Ask(monitor, "info virtio");
  if (!listing.ok()) return Closed(listing.status(), text);
  bool any = false;
  for (const VirtioDevice &device : ParseVirtioDevices(*listing)) {
    if (device.name != kBlockName) continue;
    any = true;
    absl::StrAppend(&text, kStatePrefix, " device ", device.path, " [",
                    device.name, "]\n");
    absl::StatusOr<std::string> status = Ask(
        monitor, absl::StrCat("info virtio-queue-status ", device.path, " 0"));
    if (!status.ok()) return Closed(status.status(), text);
    absl::StrAppend(&text, FormatQueueStatus(device.path, 0, *status));
    absl::StatusOr<std::string> element = Ask(
        monitor, absl::StrCat("info virtio-queue-element ", device.path, " 0"));
    if (!element.ok()) return Closed(element.status(), text);
    absl::StrAppend(
        &text,
        PrefixLines(absl::StrCat("element ", device.path, " 0"), *element));
  }
  if (!any) absl::StrAppend(&text, kStatePrefix, " no virtio-blk device\n");
  for (std::string_view command : {"info block", "info blockstats"}) {
    absl::StatusOr<std::string> output = Ask(monitor, command);
    if (!output.ok()) return Closed(output.status(), text);
    absl::StrAppend(&text, PrefixLines(command, *output));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
