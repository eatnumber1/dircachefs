// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/status_wire.h"

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/escaping.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

absl::Status RoundTrip(const absl::Status &status) {
  absl::StatusOr<absl::Status> parsed = ParseStatus(SerializeStatus(status));
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return parsed.ok() ? *parsed : absl::InternalError("did not parse");
}

TEST(StatusWireTest, OkStaysOk) {
  EXPECT_TRUE(RoundTrip(absl::OkStatus()).ok());
}

TEST(StatusWireTest, TheCodeAndTheMessageSurvive) {
  EXPECT_THAT(RoundTrip(absl::PermissionDeniedError("no entry")),
              StatusIs(absl::StatusCode::kPermissionDenied, "no entry"));
}

TEST(StatusWireTest, AMessageThatIsNotTextSurvives) {
  const std::string bytes("a\xff\xfe\0b\n:", 7);
  EXPECT_THAT(RoundTrip(absl::UnknownError(bytes)),
              StatusIs(absl::StatusCode::kUnknown, bytes));
}

TEST(StatusWireTest, EveryPayloadSurvives) {
  absl::Status status = absl::AbortedError("x");
  status.SetPayload("type/one", absl::Cord("first"));
  status.SetPayload("type/two", absl::Cord(std::string("\0\xff", 2)));
  absl::Status back = RoundTrip(status);
  EXPECT_EQ(back.GetPayload("type/one"), absl::Cord("first"));
  EXPECT_EQ(back.GetPayload("type/two"), absl::Cord(std::string("\0\xff", 2)));
  EXPECT_FALSE(back.GetPayload("type/three").has_value());
}

TEST(StatusWireTest, AnErrnoStatusKeepsItsExactMessageAndItsErrno) {
  absl::Status back = RoundTrip(ErrnoToStatus(ENOENT, "open x"));
  EXPECT_THAT(back, StatusIs(absl::StatusCode::kNotFound,
                             "open x: No such file or directory"));
  EXPECT_EQ(StatusToErrno(back), ENOENT);
}

TEST(StatusWireTest, BytesThatAreNotAStatusAreRejected) {
  constexpr std::string_view kValue = "first";
  absl::Status status = absl::AbortedError("x");
  status.SetPayload("type/one", absl::Cord(kValue));
  std::string whole = SerializeStatus(status);
  // The last field: its length and its content.
  std::string value =
      whole.substr(whole.size() - sizeof(size_t) - kValue.size());
  for (const std::string &bytes :
       {std::string("\xff\xff\xff"), std::string(),
        whole.substr(0, whole.size() - 1),             // the value, cut short
        whole.substr(0, whole.size() - value.size()),  // a URL with no value
        value + value}) {                              // no number is first
    EXPECT_THAT(ParseStatus(bytes),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("not a serialized Status")))
        << absl::CHexEscape(bytes);
  }
}

}  // namespace
}  // namespace dcfs
