// SPDX-License-Identifier: MIT
// What run-qemu.sh asks of the host's pressure stall information (PSI), in
// the modes of main() below. The CPU file is $DCFS_PRESSURE_FILE (else
// /proc/pressure/cpu), the IO file $DCFS_IO_PRESSURE_FILE (else
// /proc/pressure/io). A usage error: nothing on standard output, a reason on
// standard error and status 2. A file with no usable total is "not available"
// in the notes.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"

namespace {

constexpr double kStarvedPercent = 20;

int NoAnswer(const std::string &path, const std::string &reason) {
  std::fprintf(stderr, "pressure_probe: %s: %s\n", path.c_str(),
               reason.c_str());
  return 2;
}

std::string FileOr(const char *env, const char *fallback) {
  const char *value = std::getenv(env);
  return value != nullptr ? value : fallback;
}

std::string CpuFile() {
  return FileOr("DCFS_PRESSURE_FILE", "/proc/pressure/cpu");
}

std::string IoFile() {
  return FileOr("DCFS_IO_PRESSURE_FILE", "/proc/pressure/io");
}

// The "some" total of `path` in microseconds, or nothing: the file cannot be
// read, has no "some" line or total, or the total is not a non-negative
// integer that fits an int64 (SimpleAtoi checks the range).
std::optional<int64_t> ReadTotal(const std::string &path) {
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    std::string_view rest = line;
    if (!absl::ConsumePrefix(&rest, "some ")) {
      continue;
    }
    for (std::string_view field : absl::StrSplit(rest, ' ')) {
      if (absl::ConsumePrefix(&field, "total=")) {
        int64_t total = 0;
        if (absl::SimpleAtoi(field, &total) && total >= 0) {
          return total;
        }
        return std::nullopt;
      }
    }
    return std::nullopt;
  }
  return std::nullopt;
}

// The two totals of `state`, one per line; a line is empty for no total.
std::vector<std::optional<int64_t>> Totals(const std::string &state) {
  std::vector<std::optional<int64_t>> totals(2);
  std::ifstream in(state);
  std::string line;
  for (std::optional<int64_t> &total : totals) {
    int64_t value = 0;
    if (std::getline(in, line) && absl::SimpleAtoi(line, &value)) {
      total = value;
    }
  }
  return totals;
}

std::vector<std::string> Lines(const std::string &path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  lines.resize(3);
  return lines;
}

std::string Quoted(const std::string &text) {
  return absl::StrCat("'", absl::StrReplaceAll(text, {{"'", "'\\''"}}), "'");
}

// Sets *share (percent of the wall) and returns the note for `label`.
std::string Note(const char *label, const std::string &path,
                 std::optional<int64_t> before, double wall, double *share) {
  const std::optional<int64_t> after = ReadTotal(path);
  *share = 0;
  if (!before || !after) {
    return absl::StrCat(label, " not available (", path, ")");
  }
  const double moved = static_cast<double>(*after - *before) / 1e6;
  *share = 100 * moved / wall;
  return absl::StrFormat("%s %.1f s (%.0f%% of the wall)", label, moved,
                         *share);
}

int Begin(const std::string &state) {
  std::error_code ignored;
  std::filesystem::remove(state + ".notes", ignored);
  std::ofstream out(state);
  for (const std::string &path : {CpuFile(), IoFile()}) {
    const std::optional<int64_t> total = ReadTotal(path);
    out << (total ? absl::StrCat(*total) : "") << "\n";
  }
  return out ? 0 : NoAnswer(state, "cannot be written");
}

int End(const std::string &state, double start, double end,
        const std::string &log) {
  const std::vector<std::optional<int64_t>> before = Totals(state);
  const double wall = end - start;
  double cpu_share = 0;
  double io_share = 0;
  const std::string cpu = Note(
      "host CPU pressure", CpuFile(),
      before[0], wall, &cpu_share);
  const std::string io =
      Note("IO pressure", IoFile(),
           before[1], wall, &io_share);
  const bool starved = cpu_share >= kStarvedPercent;
  const std::string tag = starved ? " [load-starved]" : "";
  std::ofstream(state + ".notes") << cpu << "\n" << io << "\n" << tag << "\n";
  std::printf("LOAD_NOTE=%s\nLOAD_TAG=%s\n", Quoted(cpu).c_str(),
              Quoted(tag).c_str());
  if (starved) {
    const std::string message = absl::StrFormat(
        "run-qemu.sh: load-starved: the host had a task waiting for a CPU "
        "for %.0f%% or more of this run's wall time (%s): a timeout or a "
        "slow run here is the host's load",
        kStarvedPercent, cpu);
    std::fprintf(stderr, "%s\n", message.c_str());
    std::ofstream(log, std::ios::app) << message << "\n";
  }
  return 0;
}

int Verdict(const std::string &state, std::string text) {
  const std::vector<std::string> notes = Lines(state + ".notes");
  std::string_view body = text;
  if (absl::StartsWith(body, "FAIL") && !notes[0].empty() &&
      absl::ConsumeSuffix(&body, ")")) {
    text = absl::StrCat(body, "; ", notes[0], ", ", notes[1], ")");
  }
  std::printf("%s%s\n", text.c_str(), notes[2].c_str());
  return 0;
}

}  // namespace

// --begin STATE: the totals of both files in STATE. --end STATE START END LOG:
// the shell assignments LOAD_NOTE and LOAD_TAG for how much of the wall (START
// to END, seconds) the pressure was since --begin, the notes in STATE.notes
// and, for a run the host's CPU starved, a message on standard error and in
// LOG. --verdict STATE TEXT: TEXT with the notes in a FAIL's parentheses and
// the tag at its end.
int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "--begin" && argc == 3) {
    return Begin(argv[2]);
  }
  double start = 0;
  double end = 0;
  if (mode == "--end" && argc == 6 && absl::SimpleAtod(argv[3], &start) &&
      absl::SimpleAtod(argv[4], &end)) {
    return End(argv[2], start, end, argv[5]);
  }
  if (mode == "--verdict" && argc == 4) {
    return Verdict(argv[2], argv[3]);
  }
  return NoAnswer(
      mode, "usage: --begin STATE | --end STATE START END LOG | --verdict "
            "STATE TEXT");
}
