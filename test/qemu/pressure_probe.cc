// SPDX-License-Identifier: MIT
// What run-qemu.sh asks of the host's pressure stall information (PSI), in
// the modes of main() below. The CPU file is $DCFS_PRESSURE_FILE (else
// /proc/pressure/cpu), the IO file $DCFS_IO_PRESSURE_FILE (else
// /proc/pressure/io). No answer: nothing on standard output, a reason on
// standard error and status 2.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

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

// The "some" total of `path`, or the reason there is none.
std::optional<std::string> ReadTotal(const std::string &path,
                                     std::string *reason) {
  std::ifstream in(path);
  if (!in) {
    *reason = "cannot be read";
    return std::nullopt;
  }
  const std::string kSome = "some ";
  const std::string kTotal = " total=";
  std::string line;
  while (std::getline(in, line)) {
    if (line.compare(0, kSome.size(), kSome) != 0) {
      continue;
    }
    const size_t at = line.find(kTotal);
    if (at == std::string::npos) {
      *reason = "the some line has no total";
      return std::nullopt;
    }
    std::string total = line.substr(at + kTotal.size());
    if (total.empty() || total.size() > 18 ||
        total.find_first_not_of("0123456789") != std::string::npos) {
      *reason = "the some total is not a decimal integer";
      return std::nullopt;
    }
    return total;
  }
  *reason = "has no some line";
  return std::nullopt;
}

std::string TotalOrEmpty(const std::string &path) {
  std::string reason;
  return ReadTotal(path, &reason).value_or("");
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
  std::string quoted = "'";
  for (char c : text) {
    quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
  }
  return quoted + "'";
}

// Sets *share (percent of the wall) and returns the note for `label`.
std::string Note(const char *label, const std::string &path,
                 const std::string &before, double wall, double *share) {
  const std::string after = TotalOrEmpty(path);
  *share = 0;
  if (before.empty() || after.empty()) {
    return std::string(label) + " not available (" + path + ")";
  }
  const double moved = (std::strtod(after.c_str(), nullptr) -
                        std::strtod(before.c_str(), nullptr)) /
                       1e6;
  *share = 100 * moved / wall;
  char text[160];
  std::snprintf(text, sizeof text, "%s %.1f s (%.0f%% of the wall)", label,
                moved, *share);
  return text;
}

int Begin(const std::string &state) {
  std::ofstream out(state);
  out << TotalOrEmpty(FileOr("DCFS_PRESSURE_FILE", "/proc/pressure/cpu"))
      << "\n"
      << TotalOrEmpty(FileOr("DCFS_IO_PRESSURE_FILE", "/proc/pressure/io"))
      << "\n";
  return out ? 0 : NoAnswer(state, "cannot be written");
}

int End(const std::string &state, double start, double end,
        const std::string &log) {
  const std::vector<std::string> before = Lines(state);
  const double wall = end - start;
  double cpu_share = 0;
  double io_share = 0;
  const std::string cpu = Note(
      "host CPU pressure", FileOr("DCFS_PRESSURE_FILE", "/proc/pressure/cpu"),
      before[0], wall, &cpu_share);
  const std::string io =
      Note("IO pressure", FileOr("DCFS_IO_PRESSURE_FILE", "/proc/pressure/io"),
           before[1], wall, &io_share);
  const bool starved = cpu_share >= kStarvedPercent;
  const std::string tag = starved ? " [load-starved]" : "";
  std::ofstream(state + ".notes") << cpu << "\n" << io << "\n" << tag << "\n";
  std::printf("LOAD_NOTE=%s\nLOAD_TAG=%s\n", Quoted(cpu).c_str(),
              Quoted(tag).c_str());
  if (starved) {
    const std::string message =
        "run-qemu.sh: load-starved: the host had a task waiting for a CPU "
        "for 20% or more of this run's wall time (" +
        cpu + "): a timeout or a slow run here is the host's load";
    std::fprintf(stderr, "%s\n", message.c_str());
    std::ofstream(log, std::ios::app) << message << "\n";
  }
  return 0;
}

int Verdict(const std::string &state, std::string text) {
  const std::vector<std::string> notes = Lines(state + ".notes");
  if (text.compare(0, 4, "FAIL") == 0 && !notes[0].empty() &&
      text.back() == ')') {
    text.pop_back();
    text += "; " + notes[0] + ", " + notes[1] + ")";
  }
  std::printf("%s%s\n", text.c_str(), notes[2].c_str());
  return 0;
}

}  // namespace

// FILE: the "some" total of FILE in microseconds. --begin STATE: the totals of
// both files in STATE. --end STATE START END LOG: the shell assignments
// LOAD_NOTE and LOAD_TAG for how much of the wall (START to END, seconds) the
// pressure was since --begin, the notes in STATE.notes and, for a run the
// host's CPU starved, a message on standard error and in LOG. --verdict STATE
// TEXT: TEXT with the notes in a FAIL's parentheses and the tag at its end.
int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "--begin" && argc == 3) {
    return Begin(argv[2]);
  }
  if (mode == "--end" && argc == 6) {
    return End(argv[2], std::strtod(argv[3], nullptr),
               std::strtod(argv[4], nullptr), argv[5]);
  }
  if (mode == "--verdict" && argc == 4) {
    return Verdict(argv[2], argv[3]);
  }
  std::string path;
  if (argc > 1) {
    path = argv[1];
  } else if (const char *env = std::getenv("DCFS_PRESSURE_FILE")) {
    path = env;
  } else {
    return NoAnswer("(none)", "no file given");
  }
  std::string reason;
  const std::optional<std::string> total = ReadTotal(path, &reason);
  if (!total) {
    return NoAnswer(path, reason);
  }
  std::printf("%s\n", total->c_str());
  return 0;
}
