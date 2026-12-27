// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/status.h"

#include <cerrno>
#include <cstring>
#include <string>
#include <utility>

#include "absl/base/log_severity.h"
#include "absl/log/scoped_mock_log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/types/source_location.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::HasSubstr;

TEST(ErrnoNameRoundTripTest, AliasNamesAreKnown) {
  // Names that share a value with the canonical one strerrorname_np gives.
  EXPECT_THAT(ErrorNameToErrno("EOPNOTSUPP"), IsOkAndHolds(ENOTSUP));
  EXPECT_THAT(ErrorNameToErrno("ENOTSUP"), IsOkAndHolds(ENOTSUP));
}

TEST(ErrnoNameRoundTripTest, ExhaustiveOverAllErrnoValues) {
  // Every errno value the C library knows a canonical name for (via
  // strerrorname_np) must round-trip both ways through our own table:
  // name -> errno must recover the original number, and the canonical name
  // ErrnoToErrorName() produces for that number must itself map back to it.
  // since both names are table entries for the very same numeric constant.
  for (int e = 1; e <= 134; ++e) {
    const char *name = strerrorname_np(e);
    if (name == nullptr) continue;

    EXPECT_THAT(ErrorNameToErrno(name), IsOkAndHolds(e))
        << "errno " << e << " (" << name << ")";

    std::string canonical_name = ErrnoToErrorName(e);
    EXPECT_THAT(ErrorNameToErrno(canonical_name), IsOkAndHolds(e))
        << "errno " << e << " (canonical name " << canonical_name << ")";
  }
}

TEST(ErrnoNameRoundTripTest, UnknownNumberRoundTrips) {
  // Not (plausibly) a real errno value on this platform.
  constexpr int kBogus = 999999;
  std::string name = ErrnoToErrorName(kBogus);
  EXPECT_THAT(ErrorNameToErrno(name), IsOkAndHolds(kBogus));
}

TEST(ErrnoNameRoundTripTest, UnknownNameFails) {
  for (std::string_view name :
       {"NOT_A_REAL_ERRNO_NAME", "UNKNOWN ()", "UNKNOWN (1x)"}) {
    EXPECT_THAT(ErrorNameToErrno(name), StatusIs(absl::StatusCode::kNotFound))
        << name;
  }
}

TEST(ErrnoPayloadTest, ErrnoToStatusSetsPayload) {
  absl::Status st = ErrnoToStatus(ENOENT, "open");
  EXPECT_THAT(GetErrnoFromStatus(st), IsOkAndHolds(ENOENT));
}

TEST(ErrnoPayloadTest, OkStatusHasNoPayload) {
  EXPECT_THAT(GetErrnoFromStatus(absl::OkStatus()), IsOkAndHolds(0));
}

// docs/style.md 1.7: the handler that replies logs an error at ERROR only if
// dcfs produced it. An errno from a syscall is the backing filesystem's
// answer; a status with no errno, or built by ProducedErrnoToStatus, is dcfs's.
TEST(ProducedByDcfsTest, OnlyAForwardedErrnoIsNotDcfsOwn) {
  EXPECT_FALSE(ProducedByDcfs(absl::OkStatus()));
  EXPECT_FALSE(ProducedByDcfs(ErrnoToStatus(ENOENT, "openat")));
  EXPECT_TRUE(ProducedByDcfs(InternalErrorBuilder() << "broken"));
  EXPECT_TRUE(ProducedByDcfs(absl::AbortedError("sqlite busy")));
  EXPECT_TRUE(ProducedByDcfs(ProducedErrnoToStatus(EAGAIN, "kept changing")));
}

// An errno that describes dcfs's own process (it ran out of descriptors or
// memory, or has a bug), not the backing filesystem's answer, is dcfs's.
TEST(ProducedByDcfsTest, ErrnosOfDcfsOwnProcessAreDcfsOwn) {
  for (int err : {EMFILE, ENFILE, ENOMEM, EBADF, EFAULT}) {
    EXPECT_TRUE(ProducedByDcfs(ErrnoToStatus(err, "openat"))) << err;
  }
  EXPECT_FALSE(ProducedByDcfs(ErrnoToStatus(EEXIST, "mkdirat")));
  // A payload that names no errno says nothing of the backing filesystem.
  absl::Status unreadable = absl::NotFoundError("x");
  unreadable.SetPayload(kErrnoTypeUrl, absl::Cord("NOT_AN_ERRNO_NAME"));
  EXPECT_TRUE(ProducedByDcfs(unreadable));
}

TEST(ProducedByDcfsTest, MarkProducedByDcfsKeepsTheErrno) {
  absl::Status marked = MarkProducedByDcfs(ErrnoToStatus(ENOENT, "openat"));
  EXPECT_TRUE(ProducedByDcfs(marked));
  EXPECT_EQ(StatusToErrno(marked), ENOENT);
  EXPECT_TRUE(MarkProducedByDcfs(absl::OkStatus()).ok());
}

TEST(ProducedByDcfsTest, ProducedErrnoToStatusKeepsTheErrno) {
  absl::Status status = ProducedErrnoToStatus(ENOTSUP, "refused");
  EXPECT_THAT(GetErrnoFromStatus(status), IsOkAndHolds(ENOTSUP));
  EXPECT_EQ(StatusToErrno(status), ENOTSUP);
  absl::Status with_context = absl::StatusBuilder(status) << "while testing";
  EXPECT_TRUE(ProducedByDcfs(with_context));
}

// The builder is made on the line of the call, so its recorded source
// location must be that line: `call` is the default argument, evaluated at the
// call site of ExpectHelper, as the helper's own default is evaluated at its.
void ExpectHelper(absl::StatusBuilder builder, absl::StatusCode expected_code,
                  absl::SourceLocation call = absl::SourceLocation::current()) {
  EXPECT_EQ(builder.source_location().line(), call.line());
  EXPECT_EQ(std::string_view(builder.source_location().file_name()),
            std::string_view(call.file_name()));
  absl::Status status = std::move(builder) << "went wrong: " << 42;
  EXPECT_THAT(status, StatusIs(expected_code, "went wrong: 42"));
  // The Status itself records the call site, not only the builder.
  ASSERT_FALSE(status.GetSourceLocations().empty());
  EXPECT_EQ(status.GetSourceLocations().front().line(), call.line());
  EXPECT_FALSE(status.GetPayload(kErrnoTypeUrl).has_value());
}

TEST(ErrorBuilderTest, EachHelperHasItsCodeMessageAndCallerLine) {
  ExpectHelper(InternalErrorBuilder(), absl::StatusCode::kInternal);
  ExpectHelper(FailedPreconditionErrorBuilder(),
               absl::StatusCode::kFailedPrecondition);
  ExpectHelper(NotFoundErrorBuilder(), absl::StatusCode::kNotFound);
  ExpectHelper(InvalidArgumentErrorBuilder(),
               absl::StatusCode::kInvalidArgument);
  ExpectHelper(AbortedErrorBuilder(), absl::StatusCode::kAborted);
  ExpectHelper(UnimplementedErrorBuilder(), absl::StatusCode::kUnimplemented);
  ExpectHelper(AlreadyExistsErrorBuilder(), absl::StatusCode::kAlreadyExists);
  ExpectHelper(ResourceExhaustedErrorBuilder(),
               absl::StatusCode::kResourceExhausted);
}

TEST(ErrorBuilderTest, ConvertsToStatusOrAndKeepsAnExplicitLocation) {
  auto f = []() -> absl::StatusOr<int> {
    return NotFoundErrorBuilder() << "no row " << 7;
  };
  EXPECT_THAT(f(), StatusIs(absl::StatusCode::kNotFound, "no row 7"));
  absl::StatusBuilder b = InternalErrorBuilder(absl::SourceLocation::current());
  EXPECT_EQ(b.source_location().line(), __LINE__ - 1);
}

TEST(ErrnoPayloadTest, MissingPayloadIsNotFound) {
  EXPECT_THAT(GetErrnoFromStatus(absl::InternalError("no payload here")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(ErrnoPayloadTest, SurvivesStatusBuilderAnnotation) {
  absl::Status original = ErrnoToStatus(ENOENT, "open");
  absl::Status annotated = absl::StatusBuilder(original)
                           << " while doing something";
  EXPECT_THAT(GetErrnoFromStatus(annotated), IsOkAndHolds(ENOENT));
}

TEST(ErrnoPayloadTest, SurvivesAbslReturnIfErrorAnnotation) {
  absl::Status original = ErrnoToStatus(ENOENT, "open");
  auto wrapper = [&]() -> absl::Status {
    RETURN_IF_ERROR(original) << "while doing something";
    return absl::OkStatus();
  };
  absl::Status wrapped = wrapper();
  ASSERT_FALSE(wrapped.ok());
  EXPECT_THAT(GetErrnoFromStatus(wrapped), IsOkAndHolds(ENOENT));
}

TEST(CarriedErrnoTest, IsTheErrnoOrNone) {
  EXPECT_EQ(CarriedErrno(ErrnoToStatus(EMFILE, "open")), EMFILE);
  // One with no name.
  constexpr int kNameless = 4000;
  EXPECT_EQ(CarriedErrno(ErrnoToStatus(kNameless, "?")), kNameless);
  EXPECT_EQ(CarriedErrno(absl::OkStatus()), 0);
  // StatusToErrno would say ENOENT.
  EXPECT_EQ(CarriedErrno(absl::NotFoundError("no row")), 0);
}

TEST(StatusToErrnoTest, OkStatusIsZero) {
  EXPECT_EQ(StatusToErrno(absl::OkStatus()), 0);
}

TEST(StatusToErrnoTest, PrefersPayloadOverCodeTable) {
  // EACCES maps to absl::StatusCode::kPermissionDenied, whose code-table
  // fallback is EPERM (see StatusToErrno's table in status.cc); the payload
  // should win, giving back the original EACCES.
  absl::Status with_payload = ErrnoToStatus(EACCES, "open");
  ASSERT_EQ(with_payload.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(StatusToErrno(with_payload), EACCES);

  // With the payload stripped, the same code falls back to the code table.
  absl::Status code_only(with_payload.code(), "open");
  EXPECT_EQ(StatusToErrno(code_only), EPERM);
}

TEST(StatusToErrnoTest, CodeTableMapsPlainCodes) {
  EXPECT_EQ(StatusToErrno(absl::NotFoundError("x")), ENOENT);
  EXPECT_EQ(StatusToErrno(absl::InvalidArgumentError("x")), EINVAL);
  EXPECT_EQ(StatusToErrno(absl::UnimplementedError("x")), ENOSYS);
  EXPECT_EQ(StatusToErrno(absl::PermissionDeniedError("x")), EPERM);
}

// Every code of the fallback table (status.cc's StatusCodeToErrno), which
// serves a status that carries no errno payload: the code of a failure that
// did not come from a syscall. kOk is not here: StatusToErrno answers 0 for
// an ok status before the table is consulted.
TEST(StatusToErrnoTest, CodeTableHasAnErrnoForEveryCode) {
  const struct {
    absl::StatusCode code;
    int want;
  } kCases[] = {
      {.code = absl::StatusCode::kCancelled, .want = ECANCELED},
      {.code = absl::StatusCode::kUnknown, .want = EPROTO},
      {.code = absl::StatusCode::kInvalidArgument, .want = EINVAL},
      {.code = absl::StatusCode::kDeadlineExceeded, .want = ETIMEDOUT},
      {.code = absl::StatusCode::kNotFound, .want = ENOENT},
      {.code = absl::StatusCode::kAlreadyExists, .want = EEXIST},
      {.code = absl::StatusCode::kPermissionDenied, .want = EPERM},
      {.code = absl::StatusCode::kResourceExhausted, .want = ENOSPC},
      {.code = absl::StatusCode::kFailedPrecondition, .want = EBUSY},
      {.code = absl::StatusCode::kAborted, .want = EDEADLK},
      {.code = absl::StatusCode::kOutOfRange, .want = ERANGE},
      {.code = absl::StatusCode::kUnimplemented, .want = ENOSYS},
      {.code = absl::StatusCode::kInternal, .want = ELIBBAD},
      {.code = absl::StatusCode::kUnavailable, .want = EAGAIN},
      {.code = absl::StatusCode::kDataLoss, .want = ENOTRECOVERABLE},
      {.code = absl::StatusCode::kUnauthenticated, .want = EPERM},
  };
  for (const auto &[code, want] : kCases) {
    EXPECT_EQ(StatusToErrno(absl::Status(code, "x")), want)
        << "code " << absl::StatusCodeToString(code);
  }
}

TEST(StatusToErrnoTest, ACodeOutsideTheEnumIsAProtocolError) {
  // absl keeps a code it does not know as it came (a status from a newer
  // library, a corrupted one): the table's default.
  EXPECT_EQ(
      StatusToErrno(absl::Status(static_cast<absl::StatusCode>(4242), "x")),
      EPROTO);
}

TEST(StatusToErrnoTest, AnUnreadablePayloadFallsBackToTheCode) {
  // A payload whose name is not an errno name (written by something else, or
  // by a build whose table differs) must not be trusted: the code decides.
  absl::Status status = absl::NotFoundError("x");
  status.SetPayload(kErrnoTypeUrl, absl::Cord("NOT_AN_ERRNO_NAME"));
  EXPECT_THAT(GetErrnoFromStatus(status),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_EQ(StatusToErrno(status), ENOENT);
}

TEST(OkIfErrnoTest, OnlyTheExpectedErrnoIsNoFailure) {
  EXPECT_THAT(OkIfErrno(ErrnoToStatus(ENOENT, "unlink"), ENOENT), IsOk());
  EXPECT_THAT(OkIfErrno(absl::OkStatus(), ENOENT), IsOk());
  absl::Status other = ErrnoToStatus(EACCES, "unlink");
  EXPECT_EQ(OkIfErrno(other, ENOENT), other);
  // One that carries no errno is not the call's answer.
  absl::Status no_row = absl::NotFoundError("no row");
  EXPECT_EQ(OkIfErrno(no_row, ENOENT), no_row);
}

TEST(LogIfFailedTest, AFailureLogsOneWarningWithTheTextAndTheStatus) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, _,
                       AllOf(HasSubstr("the cache is not flushed"),
                             HasSubstr("NOT_FOUND"), HasSubstr("no such"))))
      .Times(1);
  log.StartCapturingLogs();
  LogIfFailed(absl::NotFoundError("no such"), "the cache is not flushed");
}

TEST(LogIfFailedTest, ASuccessLogsNothing) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(_, _, _)).Times(0);
  log.StartCapturingLogs();
  LogIfFailed(absl::OkStatus(), "the cache is not flushed");
  LogIfFailed(absl::StatusOr<int>(1), "the cache is not flushed");
}

TEST(LogIfFailedTest, AStatusOrFailureLogsLikeAStatus) {
  absl::ScopedMockLog log(absl::MockLogDefault::kDisallowUnexpected);
  EXPECT_CALL(log, Log(absl::LogSeverity::kWarning, _,
                       AllOf(HasSubstr("the clock reads zero"),
                             HasSubstr("INTERNAL"), HasSubstr("no clock"))))
      .Times(1);
  log.StartCapturingLogs();
  LogIfFailed(absl::StatusOr<int>(absl::InternalError("no clock")),
              "the clock reads zero");
}

}  // namespace
}  // namespace dcfs
