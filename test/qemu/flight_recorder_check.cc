// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_recorder_check.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "test/qemu/flight_stream.h"

namespace dcfs {
namespace {

// The text of a decode or check failure, which is itself what the verdict
// says (its code adds nothing to a line a person reads).
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

constexpr std::string_view kCpuPrefix = "cpu";

// A decimal number that fits in 64 bits, and nothing else: no sign, no space.
std::optional<uint64_t> ParseCount(std::string_view text) {
  uint64_t value = 0;
  if (text.empty() || !absl::c_all_of(text, absl::ascii_isdigit) ||
      !absl::SimpleAtoi(text, &value)) {
    return std::nullopt;
  }
  return value;
}

// The value of the first line "<key>=<value>" of a record's text.
std::optional<std::string_view> FindValue(std::string_view text,
                                          std::string_view key) {
  std::string prefix = absl::StrCat(key, "=");
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (line.starts_with(prefix)) return line.substr(prefix.size());
  }
  return std::nullopt;
}

// What the stats record says of one CPU; a counter that is not there, repeated
// or not a number has no value (and a failure).
struct CpuCounters {
  std::optional<uint64_t> read_events;
  std::optional<uint64_t> dropped;
  std::optional<uint64_t> overrun;
  std::optional<uint64_t> commit_overrun;
  std::optional<uint64_t> entries;
};

// The counters of a stats line, in the order WriteFlightStatsRecord writes
// them (test/qemu/guest/flight_reader.cc), with where each goes.
constexpr std::pair<std::string_view, std::optional<uint64_t> CpuCounters::*>
    kCounters[] = {{"read_events", &CpuCounters::read_events},
                   {"dropped", &CpuCounters::dropped},
                   {"overrun", &CpuCounters::overrun},
                   {"commit_overrun", &CpuCounters::commit_overrun},
                   {"entries", &CpuCounters::entries}};

// The CPU the stats line `line`, of `words`, names; if there is none, says why
// in `failures`.
std::optional<int> StatsLineCpu(std::string_view line,
                                const std::vector<std::string_view> &words,
                                std::vector<std::string> *failures) {
  std::optional<uint64_t> cpu_number;
  if (!words.empty() && words[0].starts_with(kCpuPrefix)) {
    cpu_number = ParseCount(words[0].substr(kCpuPrefix.size()));
  }
  if (!cpu_number.has_value()) {
    failures->push_back(
        absl::StrCat("stats line \"", line, "\" is not a cpuN line"));
    return std::nullopt;
  }
  // A number beyond int is no CPU of any guest: it must not wrap onto one.
  if (*cpu_number > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
    failures->push_back(absl::StrCat("stats line \"", line, "\" names cpu",
                                     *cpu_number, ", which is no CPU"));
    return std::nullopt;
  }
  return static_cast<int>(*cpu_number);
}

// The value of `counter` among the words of the stats line of `name`; a
// counter that is missing, repeated or not a number has none, and is added to
// `failures`.
std::optional<uint64_t> ReadCounter(const std::vector<std::string_view> &words,
                                    const std::string &name,
                                    std::string_view counter,
                                    std::vector<std::string> *failures) {
  std::string prefix = absl::StrCat(counter, "=");
  int found = 0;
  std::optional<uint64_t> value;
  std::string_view text;
  for (std::string_view word : std::span(words).subspan(1)) {
    if (!word.starts_with(prefix)) continue;
    ++found;
    text = word.substr(prefix.size());
    value = ParseCount(text);
  }
  if (found == 0) {
    failures->push_back(
        absl::StrCat(name, ": counter \"", counter, "\" is missing"));
  } else if (found > 1) {
    failures->push_back(
        absl::StrCat(name, ": counter \"", counter, "\" appears twice"));
    value = std::nullopt;
  } else if (!value.has_value()) {
    failures->push_back(absl::StrCat(name, ": counter \"", counter,
                                     "\" is not a number: \"", text, "\""));
  }
  return value;
}

// Parses one stats line "cpuN key=value ..." into `counters`; every problem is
// added to `failures`.
void ParseStatsLine(std::string_view line,
                    absl::btree_map<int, CpuCounters> *counters,
                    std::vector<std::string> *failures) {
  std::vector<std::string_view> words =
      absl::StrSplit(line, ' ', absl::SkipEmpty());
  std::optional<int> cpu = StatsLineCpu(line, words, failures);
  if (!cpu.has_value()) return;
  std::string name = absl::StrCat(kCpuPrefix, *cpu);
  if (counters->contains(*cpu)) {
    failures->push_back(absl::StrCat("the stats record has ", name, " twice"));
    return;
  }
  CpuCounters &mine = (*counters)[*cpu];
  for (const auto &[counter, member] : kCounters) {
    mine.*member = ReadCounter(words, name, counter, failures);
  }
}

// The cpus count of the setup record, checking it and the uname on the way.
std::optional<uint64_t> CheckSetup(const FlightStream &stream,
                                   std::vector<std::string> *failures) {
  if (!stream.setup.has_value()) {
    failures->emplace_back("no setup record");
    return std::nullopt;
  }
  std::optional<std::string_view> uname = FindValue(*stream.setup, "uname");
  if (!uname.has_value() || uname->empty()) {
    failures->emplace_back("the setup record has no uname");
  }
  std::optional<std::string_view> cpus_text = FindValue(*stream.setup, "cpus");
  std::optional<uint64_t> cpus;
  if (cpus_text.has_value()) cpus = ParseCount(*cpus_text);
  if (!cpus.has_value() || *cpus == 0) {
    failures->emplace_back("the setup record has no cpus");
    return std::nullopt;
  }
  return cpus;
}

// What is wrong with the stream as a whole: cut, empty, or missing events.
void CheckStreamWhole(const FlightStream &stream,
                      std::vector<std::string> *failures) {
  if (stream.cut) failures->emplace_back("the stream is cut");
  if (stream.events.empty()) failures->emplace_back("the stream has no events");
  if (stream.missed_events != 0) {
    failures->push_back(absl::StrCat("the stream says it missed events (",
                                     stream.missed_events, ")"));
  }
}

// Parses every line of the stats record `stats` into `counters`.
void ParseStatsRecord(std::string_view stats,
                      absl::btree_map<int, CpuCounters> *counters,
                      std::vector<std::string> *failures) {
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    if (!absl::StripAsciiWhitespace(line).empty()) {
      ParseStatsLine(line, counters, failures);
    }
  }
}

// Every CPU the setup names, the stats list or an event came from.
absl::btree_set<int> AllCpus(
    std::optional<uint64_t> cpus, const absl::btree_map<int, uint64_t> &decoded,
    const absl::btree_map<int, CpuCounters> &counters) {
  absl::btree_set<int> all_cpus;
  for (uint64_t cpu = 0; cpu < cpus.value_or(0); ++cpu) {
    all_cpus.insert(static_cast<int>(cpu));
  }
  for (const auto &[cpu, count] : decoded) all_cpus.insert(cpu);
  for (const auto &[cpu, mine] : counters) all_cpus.insert(cpu);
  return all_cpus;
}

// What is wrong with a stats record that has no line for `cpu`, from which
// `events` events were decoded.
std::string MissingFromStats(int cpu, uint64_t events) {
  std::string name = absl::StrCat(kCpuPrefix, cpu);
  if (events > 0) {
    return absl::StrCat(name, ": decoded ", events,
                        " events, but the stats record has no ", name);
  }
  return absl::StrCat("the stats record has no ", name);
}

// What is wrong with the stats line `mine` of `cpu`, from which `events`
// events were decoded, when the setup record has `cpus` CPUs.
void CheckCpuCounters(int cpu, std::optional<uint64_t> cpus, uint64_t events,
                      const CpuCounters &mine,
                      std::vector<std::string> *failures) {
  std::string name = absl::StrCat(kCpuPrefix, cpu);
  if (cpus.has_value() && !std::cmp_less(cpu, *cpus)) {
    failures->push_back(absl::StrCat("the stats record has ", name,
                                     ", the setup record has cpus=", *cpus));
  }
  if (mine.read_events.has_value() && *mine.read_events != events) {
    failures->push_back(
        absl::StrCat(name, ": decoded ", events,
                     " events, stats say read_events=", *mine.read_events));
  }
  // Any of these nonzero is no answer (the note's "When kept"): events were
  // lost, or are still in the ring after the last drain.
  for (const auto &[counter, value] :
       {std::pair<std::string_view, std::optional<uint64_t>>{"dropped",
                                                             mine.dropped},
        {"overrun", mine.overrun},
        {"commit_overrun", mine.commit_overrun},
        {"entries", mine.entries}}) {
    if (value.has_value() && *value != 0) {
      failures->push_back(absl::StrCat(name, ": ", counter, "=", *value));
    }
  }
}

constexpr std::string_view kMarker = "flight-cpu";

// The digits of a marker's sequence number: "flight-cpuC-NNNNNN", the number
// written by the %06d of flight_decoder_test_helpers.h's MarkerEvent and the
// guest's flight_recorder_test.
constexpr size_t kMarkerSeqDigits = 6;

struct Marker {
  int cpu = -1;
  int seq = -1;
};

// The marker in `text`, which follows "flight-cpu": the CPU, a dash and six
// digits.
std::optional<Marker> ParseMarker(std::string_view text) {
  std::vector<std::string_view> parts = absl::StrSplit(text, '-');
  Marker marker;
  if (parts.size() < 2 || !absl::SimpleAtoi(parts[0], &marker.cpu) ||
      !absl::SimpleAtoi(parts[1].substr(0, kMarkerSeqDigits), &marker.seq)) {
    return std::nullopt;
  }
  return marker;
}

// Checks that `cpu` saw markers 0, 1, 2, ... in order, `per_cpu` of them.
void CheckCpuMarkers(int cpu, const std::vector<int> &got, int per_cpu,
                     std::vector<std::string> *failures) {
  if (!std::cmp_equal(got.size(), per_cpu)) {
    failures->push_back(absl::StrCat(kCpuPrefix, cpu, " has ", got.size(),
                                     " markers, want ", per_cpu));
  }
  for (size_t i = 0; i < got.size(); ++i) {
    if (std::cmp_not_equal(got[i], i)) {
      failures->push_back(absl::StrCat(kCpuPrefix, cpu, ": marker ", got[i],
                                       " where ", i, " was due"));
      break;
    }
  }
}

}  // namespace

absl::Status CheckRecorderStream(std::string_view bytes) {
  absl::StatusOr<FlightStream> stream = DecodeFlightStream(bytes);
  if (!stream.ok()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "the stream does not decode: ", StatusToString(stream.status())));
  }
  std::vector<std::string> failures;
  std::optional<uint64_t> cpus = CheckSetup(*stream, &failures);
  CheckStreamWhole(*stream, &failures);

  absl::btree_map<int, uint64_t> decoded;
  for (const FlightFrameEvent &event : stream->events) ++decoded[event.cpu];

  absl::btree_map<int, CpuCounters> counters;
  if (!stream->stats.has_value()) {
    failures.emplace_back("no stats record");
  } else {
    ParseStatsRecord(*stream->stats, &counters, &failures);
  }

  for (int cpu : AllCpus(cpus, decoded, counters)) {
    uint64_t events = decoded.contains(cpu) ? decoded.at(cpu) : 0;
    auto found = counters.find(cpu);
    if (found == counters.end()) {
      // Only a stats record that is there can lack a CPU.
      if (stream->stats.has_value()) {
        failures.push_back(MissingFromStats(cpu, events));
      }
      continue;
    }
    CheckCpuCounters(cpu, cpus, events, found->second, &failures);
  }
  if (failures.empty()) return absl::OkStatus();
  return absl::InvalidArgumentError(absl::StrJoin(failures, "; "));
}

absl::Status CheckKilledStream(std::string_view bytes, std::string_view comm) {
  absl::StatusOr<FlightStream> stream = DecodeFlightStream(bytes);
  if (!stream.ok()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "the stream does not decode: ", StatusToString(stream.status())));
  }
  std::vector<std::string> failures;
  if (!stream->setup.has_value()) failures.emplace_back("no setup record");
  if (stream->stats.has_value()) {
    failures.emplace_back("has a stats record, so the recorder stopped");
  }
  if (!absl::c_any_of(stream->events, [&](const FlightFrameEvent &event) {
        return event.payload.find(comm) != std::string::npos;
      })) {
    failures.push_back(absl::StrCat("no event of ", comm));
  }
  if (failures.empty()) return absl::OkStatus();
  return absl::InvalidArgumentError(absl::StrJoin(failures, "; "));
}

absl::Status CheckMarkers(std::string_view bytes, int cpus, int per_cpu) {
  absl::StatusOr<FlightStream> stream = DecodeFlightStream(bytes);
  if (!stream.ok()) {
    return absl::InvalidArgumentError(absl::StrCat(
        "the stream does not decode: ", StatusToString(stream.status())));
  }
  std::vector<std::string> failures;
  // The sequence numbers of each CPU's markers, in the order they came.
  absl::btree_map<int, std::vector<int>> seen;
  for (const FlightFrameEvent &event : stream->events) {
    size_t at = event.payload.find(kMarker);
    if (at == std::string::npos) continue;
    std::optional<Marker> marker = ParseMarker(
        std::string_view(event.payload).substr(at + kMarker.size()));
    if (!marker.has_value()) {
      failures.emplace_back("an event has a marker that does not parse");
      continue;
    }
    if (!std::cmp_equal(marker->cpu, event.cpu)) {
      failures.push_back(absl::StrCat(kMarker, marker->cpu, "-",
                                      absl::StrFormat("%06d", marker->seq),
                                      " came on cpu", event.cpu));
    }
    seen[marker->cpu].push_back(marker->seq);
  }

  // Only the CPUs asked for are judged: a marker naming a CPU >= cpus that
  // arrives on that CPU is not a failure here (a guest has no such CPU).
  for (int cpu = 0; cpu < cpus; ++cpu) {
    CheckCpuMarkers(cpu, seen[cpu], per_cpu, &failures);
  }
  if (failures.empty()) return absl::OkStatus();
  return absl::InvalidArgumentError(absl::StrJoin(failures, "; "));
}

absl::Status CheckNoRecorderStream(std::string_view bytes) {
  if (bytes.empty()) return absl::OkStatus();
  return absl::InvalidArgumentError(
      absl::StrCat("the failed recorder sent ", bytes.size(), " bytes"));
}

}  // namespace dcfs
