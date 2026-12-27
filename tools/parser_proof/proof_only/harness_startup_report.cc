// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The startup report that the daemon sends the wrapper (dcfs/mount_dcfs.cc, as
// it is), for crux-llvm. Two proofs: with ROUND_TRIP, of what is encoded; and
// without, of DecodeStartupReport for every text of LEAST_BYTES to MOST_BYTES
// bytes.
//
// Proved:
// - ROUND_TRIP: warnings and then a report, or none, decode to what was
//   encoded: the warnings, whole and in their order, whether dcfs is ready, the
//   exit status (0 to 255) and the message, for any bytes of each and the
//   lengths below;
// - any bytes: the answer is the reference's, which reads one byte after
//   another; a start is told as ready only for an R right after whole warnings;
//   every other answer has a status that is a failure's, but for an E with a
//   status of 0; no byte outside the text is read.
//
// Not covered: longer texts, but those of ROUND_TRIP (from one warning to the
// next the reader keeps its place and the warnings so far); the words of dcfs's
// own two messages, but that there are some; and with ROUND_TRIP, that no byte
// is read before it is written (any_heap_stub.cc gives such a byte any value).

#include <array>
#include <cstddef>
#include <string_view>
#ifdef ROUND_TRIP
#include <string>
#include <tuple>
#endif

#include "dcfs/exit_status.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

#ifdef ROUND_TRIP

enum class Sent { kReady, kFailed, kNothing };

// What the daemon sends for warnings of `kWarnings` bytes each, and a report
// with a message of `kMessage`.
template <size_t kMessage, size_t... kWarnings>
void ProveRoundTrip(Sent sent) {
  std::tuple<AnyText<kWarnings>...> warnings;
  AnyText<kMessage> message;
  AnyText<1> status;
  int exit_status = static_cast<unsigned char>(status.bytes[0]);

  std::string bytes;
  std::apply(
      [&](const auto &...warning) {
        ((bytes += EncodeStartupWarning(warning.view())), ...);
      },
      warnings);
  if (sent == Sent::kReady) {
    bytes += EncodeStartupReport({.ready = true, .message = ""});
  } else if (sent == Sent::kFailed) {
    bytes += EncodeStartupReport({.ready = false,
                                  .exit_status = exit_status,
                                  .message = std::string(message.view())});
  }
  StartupReport report = DecodeStartupReport(bytes);

  CheckText(report.ready == (sent == Sent::kReady), "ready");
  CheckText(report.unreported == (sent == Sent::kNothing), "unreported");
  if (sent == Sent::kFailed) {
    CheckText(report.exit_status == exit_status, "status");
    CheckText(SameText(report.message, message.view()), "message");
  }
  if (sent == Sent::kNothing) {
    CheckText(report.exit_status == kMountExitFailure, "status-of-none");
  }
  CheckText(report.warnings.size() == sizeof...(kWarnings), "warnings");
  if (report.warnings.size() != sizeof...(kWarnings)) return;
  std::apply(
      [&](const auto &...warning) {
        size_t i = 0;
        (CheckText(SameText(report.warnings[i++], warning.view()), "warning"),
         ...);
      },
      warnings);
#ifdef VACUITY_ACCEPT
  CheckText(!report.ready, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(report.ready, "vacuity-refuse");
#endif
}

void ProveAll() {
  // A length of two digits, and one past what a string keeps in itself.
  constexpr size_t kTwoDigits = 10;
  constexpr size_t kPastOwn = 23;
  for (Sent sent : {Sent::kReady, Sent::kFailed, Sent::kNothing}) {
    ProveRoundTrip<0>(sent);
    ProveRoundTrip<1, 0>(sent);
    ProveRoundTrip<2, 1>(sent);
    ProveRoundTrip<3, 2, 3>(sent);
    ProveRoundTrip<1, 0, 0>(sent);
    ProveRoundTrip<kPastOwn, kTwoDigits, 1>(sent);
    ProveRoundTrip<1, 1, kPastOwn>(sent);
  }
}

#else

// What a text says.
struct Read {
  enum class What { kReady, kFailed, kNothing, kUnintelligible };
  What what = What::kNothing;
  struct Piece {
    size_t at = 0;
    size_t size = 0;
  };
  std::array<Piece, MOST_BYTES> warnings = {};
  size_t count = 0;
  // Of a report, the place of the byte after its letter.
  size_t at = 0;
};

bool IsSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// The number that `text` is: digits, with a plus or none before them, and any
// white space around both; false if it is none. (absl::SimpleAtoi takes these;
// the daemon sends digits alone.)
bool NumberOf(std::string_view text, size_t &number) {
  constexpr size_t kTen = 10;
  enum class State { kBefore, kSigned, kDigits, kAfter };
  State state = State::kBefore;
  number = 0;
  for (char c : text) {
    if (c >= '0' && c <= '9' && state != State::kAfter) {
      state = State::kDigits;
      number = (number * kTen) + static_cast<size_t>(c - '0');
    } else if (c == '+' && state == State::kBefore) {
      state = State::kSigned;
    } else if (IsSpace(c) && state != State::kSigned) {
      if (state == State::kDigits) state = State::kAfter;
    } else {
      return false;
    }
  }
  return state == State::kDigits || state == State::kAfter;
}

Read ReadPlainly(std::string_view text) {
  Read read;
  size_t at = 0;
  while (at < text.size() && text[at] == 'W') {
    size_t colon = at + 1;
    while (colon < text.size() && text[colon] != ':') ++colon;
    size_t size = 0;
    if (colon == text.size() ||
        !NumberOf(text.substr(at + 1, colon - at - 1), size) ||
        size > text.size() - colon - 1) {
      return {.what = Read::What::kUnintelligible};
    }
    read.warnings[read.count++] = {.at = colon + 1, .size = size};
    at = colon + 1 + size;
  }
  read.at = at + 1;
  if (at == text.size()) return read;
  if (text[at] == 'R') {
    read.what = Read::What::kReady;
  } else if (text[at] == 'E' && read.at < text.size()) {
    read.what = Read::What::kFailed;
  } else {
    return {.what = Read::What::kUnintelligible};
  }
  return read;
}

void Prove(std::string_view text) {
  Read read = ReadPlainly(text);

  StartupReport report = DecodeStartupReport(text);

  CheckText(report.ready == (read.what == Read::What::kReady), "ready");
  CheckText(report.unreported == (read.what == Read::What::kNothing),
            "unreported");
  if (read.what == Read::What::kFailed) {
    int exit_status = static_cast<unsigned char>(text[read.at]);
    CheckText(report.exit_status == exit_status, "status");
    CheckText(SameText(report.message, text.substr(read.at + 1)), "message");
  } else if (read.what != Read::What::kReady) {
    CheckText(report.exit_status == kMountExitFailure, "status-of-none");
    CheckText(!report.message.empty(), "no-message");
  }
  CheckText(report.warnings.size() == read.count, "warnings");
  if (report.warnings.size() != read.count) return;
  for (size_t i = 0; i < read.count; ++i) {
    CheckText(SameText(report.warnings[i],
                       text.substr(read.warnings[i].at, read.warnings[i].size)),
              "warning");
  }
#ifdef VACUITY_ACCEPT
  CheckText(!report.ready, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(report.ready, "vacuity-refuse");
#endif
}

#endif

}  // namespace
}  // namespace dcfs

int main() {
#ifdef ROUND_TRIP
  dcfs::ProveAll();
#else
  dcfs::ForEachLength<LEAST_BYTES, MOST_BYTES>(
      [](std::string_view text) { dcfs::Prove(text); });
#endif
  return 0;
}
