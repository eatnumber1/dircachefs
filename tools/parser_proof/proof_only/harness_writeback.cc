// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's writeback settings, as dcfs reads them at its start and again
// when one was written (dcfs/backing.cc: WritebackWatch::Open and OnChanges,
// ParseWritebackValue and InotifyEvents, as they are), for crux-llvm, over the
// stubs of the calls (writeback_stubs.cc).
//
// Proved of Open, with WHICH the setting, each beside the others:
// - it is read from its own file, which is watched before it is read, and is
//   what the file says, that many hundredths of a second, or seconds for the
//   last setting, and for a negative one, the unsigned number of 32 bits that
//   the kernel has in its place: for the numbers of one digit, the kernel's own
//   periods (500, 3000 and 43200), and the highest and the lowest int, with the
//   numbers beside them;
// - a text is refused that has no digit, that has a byte after a digit that is
//   none, or whose number is no int.
// Proved of Open, without a define: if any one of its calls fails, so does it.
// Proved of OnChanges, with CHANGES, for none to two events, in one read or in
// two, each of any watch and with any mask, with a name after it or without:
// - exactly the settings that an event is of are read again, once each, and all
//   three after an event that says that the queue overflowed. Each is then what
//   its file says, and the others are what they were;
// - it goes on until the queue is empty, and takes no byte for an event that
//   the read did not give;
// - if a setting's text is no number, that is told, the setting stays as it
//   was, and the others are read; if the queue cannot be read, that is told and
//   no setting is.
//
// Not covered: a '+', a '-' elsewhere than before the first digit, and white
// space elsewhere than the newline at the end, some of which absl's reader
// takes and the kernel never writes; other numbers in between; more events; and
// a record that is cut short, which the kernel does not give (inotify_read,
// fs/notify/inotify/inotify_user.c: an event that has no room is left for the
// next read).

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/writeback_ghost.h"
#include "tools/parser_proof/written_text.h"
#ifdef CHANGES
#include <sys/inotify.h>

#include "absl/status/status.h"
#endif

namespace dcfs {
namespace {

constexpr size_t kSeconds = 2;  // the setting that is in seconds

// A setting's text: these digits, and then a newline. crux knows the digits, so
// that it does not have to solve for the time that they are.
struct Shape {
  bool negative = false;
  std::string_view digits = "5";
  bool wrong = false;  // Whether a byte follows that no number has.
};

// What a file says, by the plain reference.
struct Setting {
  bool understood = true;
  absl::Duration value;
};

Setting Write(size_t which, const Shape &shape) {
  WrittenText &text = g_writeback.texts.at(which);
  text = {};
  if (shape.negative) text.Add('-');
  uint64_t number = text.AddNumberAfter(shape.digits, 0);
  if (shape.wrong) text.AddNoDigit();
  text.Add('\n');

  constexpr uint64_t kMost = std::numeric_limits<int32_t>::max();
  constexpr uint64_t kWrap = uint64_t{1} << 32;
  constexpr int64_t kMillisecondsEach = 10;
  bool is_int = number <= kMost + (shape.negative ? 1 : 0);
  if (shape.negative && number != 0) number = kWrap - number;
  auto units = static_cast<int64_t>(number);
  return {.understood = is_int && !shape.wrong && !shape.digits.empty(),
          .value = which == kSeconds
                       ? absl::Seconds(units)
                       : absl::Milliseconds(units * kMillisecondsEach)};
}

absl::Duration ValueOf(const WritebackSettings &settings, size_t which) {
  if (which == 0) return settings.period;
  return which == 1 ? settings.expiry : settings.atime_expiry;
}

#ifndef CHANGES

void ProveOpen(size_t which, const Shape &shape, size_t fails = kNoCall) {
  g_writeback = {};
  g_writeback.fails = fails;
  std::array<Setting, kSettingFiles> want;
  for (size_t i = 0; i < kSettingFiles; ++i) {
    want.at(i) = Write(i, i == which ? shape : Shape{});
  }
  bool good = want.at(which).understood && fails == kNoCall;

  WritebackSettings settings;
  absl::StatusOr<WritebackWatch> watch = WritebackWatch::Open(settings);

  Check(watch.ok() == good, "open-verdict");
#ifdef VACUITY_ACCEPT
  Check(!watch.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(watch.ok(), "vacuity-refuse");
#endif
  if (!watch.ok() || !good) return;
  for (size_t i = 0; i < kSettingFiles; ++i) {
    Check(ValueOf(settings, i) == want.at(i).value, "open-setting");
  }
}

#ifdef WHICH
void ProveAll() {
  for (bool negative : {false, true}) {
    for (std::string_view digits :
         {"", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "500", "3000",
          "43200", "2147483646", "2147483647", "2147483648", "2147483649",
          "4294967296"}) {
      ProveOpen(WHICH, {.negative = negative, .digits = digits});
    }
  }
  ProveOpen(WHICH, {.wrong = true});
}
#else
void ProveAll() {
  constexpr size_t kCalls = 1 + (3 * kSettingFiles);
  for (size_t call = 0; call < kCalls; ++call) ProveOpen(0, {}, call);
  ProveOpen(0, {});
}
#endif  // WHICH

#else

struct Changes {
  size_t events = 1;
  size_t each_read = 1;
  uint32_t name_bytes = 0;
  size_t wrong = kNoCall;  // The setting whose new text is no number.
  bool queue_fails = false;
};

// Queues the events; whether each setting is to be read again.
std::array<bool, kSettingFiles> Queue(const Changes &changes) {
  std::array<bool, kSettingFiles> named = {};
  g_writeback.queued = changes.events;
  g_writeback.each_read = changes.each_read;
  for (size_t i = 0; i < changes.events; ++i) {
    QueuedEvent &event = g_writeback.events.at(i);
    event = {.watch = static_cast<int>(Any32("watch")),
             .mask = Any32("mask"),
             .name_bytes = changes.name_bytes};
    for (size_t which = 0; which < kSettingFiles; ++which) {
      named.at(which) = named.at(which) || event.watch == WatchOf(which) ||
                        (event.mask & IN_Q_OVERFLOW) != 0;
    }
  }
  return named;
}

void ProveChanges(const Changes &changes) {
  g_writeback = {};
  std::array<Setting, kSettingFiles> before;
  for (size_t i = 0; i < kSettingFiles; ++i) before.at(i) = Write(i, {});
  WritebackSettings settings;
  absl::StatusOr<WritebackWatch> watch = WritebackWatch::Open(settings);
  Check(watch.ok(), "open-verdict");
  if (!watch.ok()) return;

  g_writeback.reads = {};
  g_writeback.fails = changes.queue_fails ? g_writeback.calls : kNoCall;
  std::array<bool, kSettingFiles> named = Queue(changes);
  std::array<Setting, kSettingFiles> after;
  for (size_t i = 0; i < kSettingFiles; ++i) {
    after.at(i) = Write(i, {.digits = i == changes.wrong ? "" : "7"});
  }

  absl::Status told = watch->OnChanges();

  bool good = !changes.queue_fails &&
              (changes.wrong == kNoCall || !named.at(changes.wrong));
  Check(told.ok() == good, "changes-verdict");
#ifdef VACUITY_ACCEPT
  Check(!told.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(told.ok(), "vacuity-refuse");
#endif
  Check(changes.queue_fails || g_writeback.taken == g_writeback.queued,
        "events-left");
  for (size_t i = 0; i < kSettingFiles; ++i) {
    bool again = named.at(i) && !changes.queue_fails;
    Check(g_writeback.reads.at(i) == (again ? 1 : 0), "read-again");
    absl::Duration want =
        (again && i != changes.wrong ? after : before).at(i).value;
    Check(ValueOf(settings, i) == want, "changed-setting");
  }
}

void ProveAll() {
  constexpr uint32_t kName = 16;  // a name's room (round_event_name_len)
  ProveChanges({.events = 0});
  for (uint32_t name_bytes : {uint32_t{0}, kName}) {
    ProveChanges({.name_bytes = name_bytes});
    ProveChanges({.events = 2, .each_read = 2, .name_bytes = name_bytes});
  }
  ProveChanges({.events = 2});
  for (size_t which = 0; which < kSettingFiles; ++which) {
    ProveChanges({.wrong = which});
  }
  ProveChanges({.queue_fails = true});
}

#endif  // CHANGES

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
