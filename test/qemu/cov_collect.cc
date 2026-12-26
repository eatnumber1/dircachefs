// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cov_collect.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// A tar is 512-byte blocks: a header, then the file's bytes padded to a block.
constexpr std::size_t kBlock = 512;
// The header fields read here (POSIX ustar): the name, the size in octal and
// the type of the entry.
constexpr std::size_t kNameBytes = 100;
constexpr std::size_t kSizeOffset = 124;
constexpr std::size_t kSizeBytes = 12;
constexpr std::size_t kTypeOffset = 156;
constexpr std::size_t kOctalBase = 8;

bool IsRegular(char type) { return type == '0' || type == '\0'; }

// The octal number of `field`, which ends at a NUL or a space.
absl::StatusOr<std::size_t> ParseOctal(std::string_view field) {
  std::size_t value = 0;
  for (char digit : field) {
    if (digit == '\0' || digit == ' ') break;
    if (digit < '0' || digit > '7') {
      return absl::InvalidArgumentError("a tar size is not octal");
    }
    value = (value * kOctalBase) + static_cast<std::size_t>(digit - '0');
  }
  return value;
}

// Reads `bytes` bytes from `fd`, fewer only at the end of the file.
absl::StatusOr<std::string> ReadUpTo(const FileDescriptor &fd,
                                     std::size_t bytes) {
  std::string data(bytes, '\0');
  std::size_t have = 0;
  while (have < bytes) {
    ASSIGN_OR_RETURN(std::size_t got,
                     BackingRead(fd, &data[have], bytes - have));
    if (got == 0) break;
    have += got;
  }
  data.resize(have);
  return data;
}

// The last component of the tar entry name in `header`.
std::string BaseName(std::string_view header) {
  std::string_view name = header.substr(0, kNameBytes);
  name = name.substr(0, name.find('\0'));
  return std::string(name.substr(name.rfind('/') + 1));
}

}  // namespace

absl::StatusOr<int> ExtractProfiles(const std::string &tar_path,
                                    const std::string &directory) {
  ASSIGN_OR_RETURN(FileDescriptor in,
                   BackingOpenat(DirFd::kCwd, tar_path, O_RDONLY));
  int extracted = 0;
  while (true) {
    ASSIGN_OR_RETURN(std::string header, ReadUpTo(in, kBlock));
    if (header.size() < kBlock ||
        absl::c_all_of(header, [](char c) { return c == '\0'; })) {
      break;
    }
    ASSIGN_OR_RETURN(
        std::size_t size,
        ParseOctal(std::string_view(header).substr(kSizeOffset, kSizeBytes)));
    if (size > kCoverageDiskBytes) {
      return absl::DataLossError("a tar entry larger than the disk");
    }
    std::size_t padding = (kBlock - (size % kBlock)) % kBlock;
    std::string base = BaseName(header);
    if (!IsRegular(header[kTypeOffset]) || base.empty()) {
      RETURN_IF_ERROR(
          BackingLseek(in, static_cast<off_t>(size + padding), SEEK_CUR)
              .status());
      continue;
    }
    ASSIGN_OR_RETURN(std::string bytes, ReadUpTo(in, size));
    if (bytes.size() < size) {
      return absl::DataLossError(absl::StrCat("a truncated tar entry ", base));
    }
    RETURN_IF_ERROR(
        WriteStringToFile(absl::StrCat(directory, "/", base), bytes));
    ++extracted;
    RETURN_IF_ERROR(
        BackingLseek(in, static_cast<off_t>(padding), SEEK_CUR).status());
  }
  return extracted;
}

std::string CoverageFileName(std::string_view name) {
  std::string out(name);
  for (char &c : out) {
    bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
    if (!keep) c = '_';
  }
  return absl::StrCat(out, ".dat");
}

namespace {

absl::Status CopyFile(const std::string &from, const std::string &to) {
  ASSIGN_OR_RETURN(std::string bytes, ReadFileToString(from));
  return WriteStringToFile(to, bytes);
}

// The absolute directory of the host tools' marker file `marker`.
absl::StatusOr<std::string> ToolsDirectory(const std::string &marker) {
  std::size_t slash = marker.rfind('/');
  if (slash == std::string::npos) {
    return absl::InvalidArgumentError(
        "the host tools' marker has no directory");
  }
  std::string directory = marker.substr(0, slash);
  if (directory.starts_with('/')) return directory;
  ASSIGN_OR_RETURN(std::string here, syscalls::getcwd());
  return absl::StrCat(here, "/", directory);
}

// Copies the files of the directory `from` to the directory `to`.
absl::Status CopyFiles(const std::string &from, const std::string &to) {
  // The directory is shared by the runs of one test (a power-cut test's
  // boots), whose files merge, as `cp -r` did.
  if (absl::Status made = MakeDirectory(to);
      !made.ok() && !absl::IsAlreadyExists(made)) {
    return made;
  }
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(from));
  for (const std::string &name : names) {
    RETURN_IF_ERROR(
        CopyFile(absl::StrCat(from, "/", name), absl::StrCat(to, "/", name)));
  }
  return absl::OkStatus();
}

// The copies are for looking at: a failed one is said, not a failed run.
void KeepCopies(const CoverageCollection &collection, const std::string &out,
                const std::string &raw) {
  std::string name = out.substr(out.rfind('/') + 1);
  absl::Status copied =
      CopyFile(out, absl::StrCat(collection.lcov_copy_dir, "/", name));
  if (copied.ok() && collection.keep_profraw) {
    copied = CopyFiles(raw, absl::StrCat(collection.lcov_copy_dir, "/profraw"));
  }
  if (!copied.ok()) {
    absl::FPrintF(stderr, "cov_collect: could not keep the copies: %s\n",
                  copied.ToString());
  }
}

}  // namespace

absl::Status CollectCoverage(const CoverageCollection &collection) {
  std::size_t slash = collection.disk.rfind('/');
  std::string directory =
      slash == std::string::npos ? "." : collection.disk.substr(0, slash);
  ASSIGN_OR_RETURN(std::string raw, MakeTempDirectory(directory, "profraw."));
  absl::StatusOr<int> count = ExtractProfiles(collection.disk, raw);
  if (!count.ok() || *count == 0) {
    absl::FPrintF(stderr,
                  "cov_collect: no profiles on the coverage disk (%s; no "
                  "instrumented process exited normally)\n",
                  count.status().ToString());
  }
  BackingUnlinkat(DirFd::kCwd, collection.disk, 0).IgnoreError();

  std::string out = absl::StrCat(collection.coverage_dir, "/",
                                 CoverageFileName(collection.name));
  ASSIGN_OR_RETURN(std::string tools, ToolsDirectory(collection.host_tools));
  std::string shell = absl::StrCat(tools, "/sh");
  std::vector<std::string> argv = {shell,
                                   collection.script,
                                   collection.llvm_profdata,
                                   collection.llvm_cov,
                                   raw,
                                   out};
  argv.insert(argv.end(), collection.objects.begin(), collection.objects.end());
  std::pair<std::string, std::string> path[] = {{"PATH", tools}};
  ASSIGN_OR_RETURN(ProgramRun ran, RunProgram(shell, argv, Capture::kOutput,
                                              {.environment = path}));
  absl::FPrintF(stderr, "%s", ran.output);
  if (ran.wait_status != 0) {
    return absl::InternalError(
        absl::StrCat("the profiles could not be turned into lcov (wait status ",
                     ran.wait_status, ")"));
  }

  if (!collection.lcov_copy_dir.empty()) KeepCopies(collection, out, raw);
  return absl::OkStatus();
}

}  // namespace dcfs
