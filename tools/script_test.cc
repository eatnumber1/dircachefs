// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/script_test.h"

#include <fcntl.h>

// WIFSIGNALED, WTERMSIG and WEXITSTATUS: misc-include-cleaner attributes the
// POSIX macros to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "test/qemu/spawn.h"

namespace dcfs {

absl::StatusOr<ScriptOutcome> RunScript(std::string_view path,
                                        const std::vector<std::string> &args,
                                        const ScriptOptions &options) {
  std::vector<std::string> argv = {std::string(path)};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(SpawnResult run,
                   Spawn(path, argv,
                         {.capture = options.capture,
                          .stdin_file = options.stdin_file,
                          .directory = options.directory,
                          .environment = options.environment,
                          .replace_environment = options.replace_environment}));
  // As a shell reports it: 128 plus the signal for a death by signal (bash(1),
  // "Exit Status": 128+N for a fatal signal N).
  constexpr int kSignalStatusBase = 128;
  return ScriptOutcome{
      .exit_code = WIFSIGNALED(run.wait_status)
                       ? kSignalStatusBase + WTERMSIG(run.wait_status)
                       : WEXITSTATUS(run.wait_status),
      .output = std::move(run.output)};
}

std::string ScriptEnv(std::string_view name) {
  std::string key(name);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the tests have one thread.
  return std::string(absl::NullSafeStringView(std::getenv(key.c_str())));
}

std::string ScriptPathFromEnv(std::string_view name) {
  std::string value = ScriptEnv(name);
  if (value.empty()) return "";
  return std::filesystem::absolute(value).lexically_normal().string();
}

absl::StatusOr<std::string> ScriptNewDirectory(std::string_view name) {
  std::string base = ScriptEnv("TEST_TMPDIR");
  if (base.empty()) return absl::FailedPreconditionError("no TEST_TMPDIR");
  std::filesystem::path path = std::filesystem::path(base) / name;
  std::error_code error;
  std::filesystem::remove_all(path, error);
  if (!std::filesystem::create_directories(path, error)) {
    return absl::InternalError(
        absl::StrCat("mkdir ", path.string(), ": ", error.message()));
  }
  return path.string();
}

absl::Status ScriptWriteFile(std::string_view path, std::string_view contents) {
  std::filesystem::path file{std::string(path)};
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  std::ofstream out(file, std::ios::binary);
  out << contents;
  out.close();
  if (!out) return absl::InternalError(absl::StrCat("write ", path));
  return absl::OkStatus();
}

absl::Status ScriptSetModificationTime(std::string_view path, int64_t seconds,
                                       int64_t nanoseconds) {
  struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                              {.tv_sec = seconds, .tv_nsec = nanoseconds}};
  if (seconds < 0) times[1] = {.tv_sec = 0, .tv_nsec = UTIME_NOW};
  std::string file(path);
  if (utimensat(AT_FDCWD, file.c_str(), times, 0) != 0) {
    return absl::InternalError(absl::StrCat(
        "utimensat ", path, ": ",
        std::error_code(errno, std::generic_category()).message()));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> ScriptReadFile(std::string_view path) {
  std::ifstream in{std::string(path), std::ios::binary};
  if (!in) return absl::NotFoundError(absl::StrCat("cannot read ", path));
  // In pieces and not by the character, which MemorySanitizer makes so slow
  // that an image of 32 MiB took 18 s on a runner (2026-12-27). Not by the
  // file's size either: a file of /proc has none.
  constexpr size_t kPiece = size_t{1} << 20;
  std::string contents;
  std::string piece(kPiece, '\0');
  while (in) {
    in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
    contents.append(piece, 0, static_cast<size_t>(in.gcount()));
  }
  return contents;
}

absl::StatusOr<int64_t> ScriptDiskBytes(std::string_view path) {
  // st_blocks counts 512-byte units whatever the file system's block size
  // (stat(2)).
  constexpr int64_t kBlockBytes = 512;
  struct stat st = {};
  std::string file(path);
  if (stat(file.c_str(), &st) != 0) {
    return absl::NotFoundError(absl::StrCat(
        "stat ", path, ": ",
        std::error_code(errno, std::generic_category()).message()));
  }
  return int64_t{st.st_blocks} * kBlockBytes;
}

}  // namespace dcfs
