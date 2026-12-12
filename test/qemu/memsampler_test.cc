// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's memory sampler (the awk program guest/init writes to
// /dev/memsampler.awk): once it has a sample, its file is never empty.
// guest/systemd_run.sh reads the file once, and a read that fell between a
// rewrite's truncate and its write found it empty: a systemd run whose every
// test passed failed with "no MEM line" (mount_dcfs_systemd_test,
// 2026-12-12). The sampler runs here, beside the guest's own, from /init (the
// guest/init this initramfs boots), with this binary as the `sleep` it naps
// with (a link named sleep first on PATH): at each nap it notes the file's
// inode, or that the file is empty.
#include <signal.h>
#include <sys/stat.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::SizeIs;

// guest/init, as the initramfs holds it.
constexpr char kInit[] = "/init";

// The samples the sampler takes here (-v cycles=), and so its naps.
constexpr size_t kSamples = 3;

// The environment the naps read: the sampled file, the file of naps, and
// the file that holds the sampler's pid.
constexpr char kSampledVar[] = "MEMSAMPLER_FILE";
constexpr char kNapsVar[] = "MEMSAMPLER_NAPS";
constexpr char kPidVar[] = "MEMSAMPLER_PID_FILE";

std::string Env(const char *name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): one thread reads, none writes
  const char *value = std::getenv(name);
  return value == nullptr ? "" : value;
}

// The whole of the file at `path`; empty if there is none.
std::string Contents(const std::string &path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// This binary run as `sleep`: appends the sampled file's inode, or "empty",
// to the naps; at a nap past kSamples (a sampler that does not stop at
// -v cycles=) stops the sampler.
int Nap() {
  struct stat st = {};
  bool whole = ::stat(Env(kSampledVar).c_str(), &st) == 0 && st.st_size > 0;
  std::string naps = Env(kNapsVar);
  std::ofstream(naps, std::ios::app)
      << (whole ? absl::StrCat(st.st_ino) : std::string("empty")) << '\n';
  std::vector<std::string> lines =
      absl::StrSplit(Contents(naps), '\n', absl::SkipEmpty());
  pid_t sampler = 0;
  if (lines.size() > kSamples &&
      absl::SimpleAtoi(Contents(Env(kPidVar)), &sampler)) {
    ::kill(sampler, SIGTERM);
  }
  return 0;
}

// The sampler's program, as guest/init writes it; empty if none is found.
std::string SamplerProgram() {
  std::string init = Contents(kInit);
  constexpr std::string_view kStart =
      "  cat >/dev/memsampler.awk <<'EOF_SAMPLER'\n";
  constexpr std::string_view kEnd = "\nEOF_SAMPLER\n";
  size_t start = init.find(kStart);
  if (start == std::string::npos) return "";
  start += kStart.size();
  size_t end = init.find(kEnd, start);
  if (end == std::string::npos) return "";
  return init.substr(start, end + 1 - start);
}

TEST(MemSamplerTest, ItsFileIsANewWholeFileAtEveryNap) {
  fs::path dir = fs::path(Env("TEST_TMPDIR")) / "memsampler";
  fs::path bin = dir / "bin";
  fs::create_directories(bin);
  fs::create_symlink(fs::read_symlink("/proc/self/exe"), bin / "sleep");
  std::string program = SamplerProgram();
  ASSERT_FALSE(program.empty()) << "no sampler program in " << kInit;
  std::string awk_file = dir / "memsampler.awk";
  std::ofstream(awk_file) << program;
  std::string sampled = dir / "memstat";
  std::string naps = dir / "naps";
  std::string pid_file = dir / "sampler.pid";
  std::vector<std::pair<std::string, std::string>> env = {
      // The guest's test runs with no PATH of its own.
      {"PATH", absl::StrCat(bin.string(), ":/bin:/sbin:/usr/bin:/usr/sbin")},
      {kSampledVar, sampled},
      {kNapsVar, naps},
      {kPidVar, pid_file}};
  // The pid is written before awk starts, so before its first nap.
  std::vector<std::string> argv = {
      "sh",
      "-c",
      R"(echo $$ >"$1"; exec awk -v out="$2" -v cycles="$3" -f "$4")",
      "sh",
      pid_file,
      sampled,
      absl::StrCat(kSamples),
      awk_file};
  ASSERT_OK_AND_ASSIGN(
      ProgramRun run,
      RunProgram("/bin/sh", argv, Capture::kOutput, {.environment = env}));
  std::string noted = Contents(naps);
  std::vector<std::string> inodes =
      absl::StrSplit(noted, '\n', absl::SkipEmpty());
  // A nap comes after the sampler closed the file, so this does not catch a
  // reader between a truncate and a write; the inodes below are what tell an
  // in-place rewrite from a rename.
  EXPECT_THAT(inodes, Each(Ne("empty"))) << noted;
  // A new inode at each nap: the rename freed the one before, so a
  // filesystem may give its number out again a sample later, never at once.
  for (size_t i = 1; i < inodes.size(); ++i) {
    EXPECT_NE(inodes[i], inodes[i - 1])
        << "the sampler rewrote its file in place: inodes " << noted;
  }
  EXPECT_THAT(inodes, SizeIs(kSamples)) << run.output;
  EXPECT_THAT(Contents(sampled),
              HasSubstr(absl::StrCat(" samples=", kSamples, " ")));
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::string_view name = argv[0];
  if (size_t slash = name.rfind('/'); slash != std::string_view::npos) {
    name.remove_prefix(slash + 1);
  }
  if (name == "sleep") return dcfs::Nap();
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
