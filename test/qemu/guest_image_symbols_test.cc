// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The programs of a guest image have no .debug_* sections, and the binary the
// build made (what docs/testing.md has the host symbolize a report against)
// has them and is the same program (row F2007; README.md, "Guest memory").
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

constexpr bool kExpectDebug = EXPECT_DEBUG;

using ::testing::HasSubstr;
using ::testing::Not;

std::string RunTool(const std::vector<std::string> &argv) {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(argv);
  if (!result.ok()) {
    ADD_FAILURE() << argv[0] << ": " << result.status().ToString();
    return "";
  }
  EXPECT_EQ(result->exit_code, 0) << argv[0] << ": " << result->output;
  return std::move(result->output);
}

constexpr std::size_t kCpioHeaderSize = 110;
constexpr std::size_t kCpioAlignment = 4;
constexpr std::size_t kHexDigits = 8;
constexpr std::size_t kMagicSize = 6;
constexpr int kSizeField = 6;
constexpr int kNameSizeField = 11;
constexpr std::string_view kBuildIdLabel = "Build ID: ";
// Symbols in the image's dcfs are looked up past the first instruction.
constexpr std::uint64_t kInsideFunction = 8;
constexpr std::uint64_t kMinimumFunctionSize = 16;

std::size_t RoundUp(std::size_t n) {
  return (n + kCpioAlignment - 1) / kCpioAlignment * kCpioAlignment;
}

std::size_t CpioField(std::string_view cpio, std::size_t at,
                      std::size_t index) {
  std::size_t value = 0;
  std::size_t from = at + kMagicSize + (kHexDigits * index);
  EXPECT_TRUE(absl::SimpleHexAtoi(cpio.substr(from, kHexDigits), &value));
  return value;
}

// The bytes of `name` in the newc archive `cpio`, "" when it has none.
std::string CpioFile(std::string_view cpio, std::string_view name) {
  for (std::size_t at = 0; at + kCpioHeaderSize <= cpio.size();) {
    std::size_t size = CpioField(cpio, at, kSizeField);
    std::size_t name_size = CpioField(cpio, at, kNameSizeField);
    std::string_view entry = cpio.substr(at + kCpioHeaderSize, name_size - 1);
    std::size_t data = at + RoundUp(kCpioHeaderSize + name_size);
    if (entry == "TRAILER!!!") break;
    if (entry == name || entry == absl::StrCat("./", name)) {
      return std::string(cpio.substr(data, size));
    }
    at = data + RoundUp(size);
  }
  return "";
}

std::string BuildId(const std::string &binary) {
  for (std::string_view line : absl::StrSplit(
           RunTool({RequiredVariable("READELF"), "--notes", binary}), '\n')) {
    std::size_t at = line.find(kBuildIdLabel);
    if (at != std::string_view::npos) {
      return std::string(line.substr(at + kBuildIdLabel.size()));
    }
  }
  return "";
}

// The address of a function of dcfs's own code in the symbol table of `binary`,
// plus a few bytes, in the 0x form the symbolizer takes.
std::string AddressInDcfsFunction(const std::string &binary) {
  for (std::string_view line : absl::StrSplit(
           RunTool({RequiredVariable("READELF"), "--symbols", binary}), '\n')) {
    std::vector<std::string_view> f =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    // Num: Value Size Type Bind Vis Ndx Name
    constexpr std::size_t kColumns = 8;
    constexpr std::size_t kTypeColumn = 3;
    constexpr std::size_t kNameColumn = 7;
    if (f.size() < kColumns || f[kTypeColumn] != "FUNC" ||
        !absl::StrContains(f[kNameColumn], "_ZN4dcfs")) {
      continue;
    }
    std::uint64_t value = 0;
    std::uint64_t size = 0;
    if (absl::SimpleHexAtoi(f[1], &value) && absl::SimpleAtoi(f[2], &size) &&
        size > kMinimumFunctionSize && value != 0) {
      return absl::StrCat("0x", absl::Hex(value + kInsideFunction));
    }
  }
  return "";
}

std::string Symbolize(const std::string &binary, const std::string &address) {
  return RunTool({RequiredVariable("SYMBOLIZER"), "--obj=" + binary, address});
}

class GuestImageSymbols : public ::testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> made =
        MakeTempDirectory(RequiredVariable("TEST_TMPDIR"), "image");
    ASSERT_TRUE(made.ok()) << made.status();
    const std::string &directory = *made;
    std::string cpio = RunTool({RequiredVariable("BUSYBOX"), "gzip", "-dc",
                                RequiredVariable("IMAGE")});
    std::string bytes = CpioFile(cpio, "bin/dcfs");
    ASSERT_FALSE(bytes.empty()) << "no bin/dcfs in the image";
    image_dcfs_ = directory + "/dcfs";
    ASSERT_TRUE(WriteStringToFile(image_dcfs_, bytes).ok());
    host_dcfs_ = RequiredVariable("HOST_BINARY");
  }

  std::string image_dcfs_;
  std::string host_dcfs_;
};

TEST_F(GuestImageSymbols, TheImageCopyIsTheSameProgramWithoutDebugSections) {
  std::string image_id = BuildId(image_dcfs_);
  EXPECT_FALSE(image_id.empty()) << "the image's dcfs has no build ID";
  EXPECT_EQ(image_id, BuildId(host_dcfs_))
      << "the image's dcfs is not the build's: an offset in a report would "
         "name another place; fix: the image takes the daemon of this target";
  std::string image_sections =
      RunTool({RequiredVariable("READELF"), "--sections", image_dcfs_});
  EXPECT_THAT(image_sections, Not(HasSubstr(".debug_")))
      << "the image carries debug sections no guest reads; fix: "
         "the BUILD rule that stages the program strips it (stripped.bzl)";
  EXPECT_THAT(image_sections, HasSubstr(".symtab"));
  std::string host_sections =
      RunTool({RequiredVariable("READELF"), "--sections", host_dcfs_});
  if (kExpectDebug) {
    EXPECT_THAT(host_sections, HasSubstr(".debug_info"))
        << "the build's dcfs has no debug info to symbolize against";
  }
}

TEST_F(GuestImageSymbols, AnImageOffsetSymbolizesAgainstTheBuildsBinary) {
  std::string address = AddressInDcfsFunction(image_dcfs_);
  ASSERT_FALSE(address.empty()) << "no function of dcfs in the image's dcfs";
  std::string in_image = Symbolize(image_dcfs_, address);
  std::string on_host = Symbolize(host_dcfs_, address);
  auto first_line = [](const std::string &text) {
    return std::string(text.substr(0, text.find('\n')));
  };
  EXPECT_THAT(first_line(in_image), HasSubstr("dcfs::")) << in_image;
  EXPECT_EQ(first_line(on_host), first_line(in_image))
      << "the two copies name different functions at " << address;
  if (kExpectDebug) {
    EXPECT_THAT(on_host, HasSubstr(".cc:"))
        << "the build's binary gives no file and line at " << address;
    EXPECT_THAT(on_host, Not(HasSubstr("??")));
  }
}

}  // namespace
}  // namespace dcfs
