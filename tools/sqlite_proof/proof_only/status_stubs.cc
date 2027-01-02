// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// absl::Status for the proofs over SQLite, linked over the real one after the
// setup ran with it: an error is its code alone, which absl keeps in the word
// itself. The real one is an address with a tag in its low bits, which crux
// cannot read. So no proof here says anything of a message or a payload. The
// output stream that a message may be streamed into does nothing (as in
// @bedrock//bedrock/proof:stubs, 6, whose other stand-ins would change the SQL
// that dcfs builds).
#include <cstdint>
#include <source_location>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
uintptr_t
RepOfCode(uintptr_t rep, std::string_view, std::source_location) __asm__(
    "_ZN4absl12lts_202608176Status21MakeRepFromStringViewEmNSt3__"
    "117basic_string_viewIcNS2_11char_traitsIcEEEENS2_15source_locationE");
uintptr_t RepOfCode(uintptr_t rep, std::string_view, std::source_location) {
  return rep;
}
uintptr_t SameRep(uintptr_t rep, std::source_location) __asm__(
    "_ZN4absl12lts_202608176Status21AddSourceLocationImplEmNSt3__"
    "115source_locationE");
uintptr_t SameRep(uintptr_t rep, std::source_location) { return rep; }

// absl::InvalidArgumentError, of which the compiler made one function.
absl::Status InvalidArgument(std::string_view, std::source_location) __asm__(
    "_ZN4absl12lts_2026081715status_internal13MakeErrorImplILi3EEENS0_6Status"
    "ENSt3__117basic_string_viewIcNS4_11char_traitsIcEEEENS4_15source_"
    "locationE");
absl::Status InvalidArgument(std::string_view, std::source_location) {
  return {absl::StatusCode::kInvalidArgument, ""};
}

// bedrock::ErrnoToStatus, whose errno is in a payload.
absl::Status StatusOfErrno(int error_number, std::string_view) __asm__(
    "_ZN7bedrock13ErrnoToStatusEiNSt3__117basic_string_viewIcNS0_11char_traits"
    "IcEEEE");
absl::Status StatusOfErrno(int error_number, std::string_view) {
  return {absl::ErrnoToStatusCode(error_number), ""};
}

// MakeSqliteStatus of bedrock/sqlite.cc, a local function (snapshot_proof.bzl).
absl::Status StatusOfSqlite(int code,
                            std::string_view) __asm__("proof_sqlite_status");
absl::Status StatusOfSqlite(int code, std::string_view) {
  return {sqlite3::Sqlite3ErrorCodeToCanonical(code), ""};
}

void IosBaseInit(void *absl_nonnull ios, void *absl_nullable buffer) __asm__(
    "_ZNSt3__18ios_base4initEPv");
void IosBaseInit(void *absl_nonnull, void *absl_nullable) {}
void IosBaseDestroy(void *absl_nonnull ios) __asm__("_ZNSt3__18ios_baseD2Ev");
void IosBaseDestroy(void *absl_nonnull) {}
void LocaleInit(void *absl_nonnull locale) __asm__("_ZNSt3__16localeC1Ev");
void LocaleInit(void *absl_nonnull) {}
void LocaleDestroy(void *absl_nonnull locale) __asm__("_ZNSt3__16localeD1Ev");
void LocaleDestroy(void *absl_nonnull) {}
void SentryInit(bool &sentry, void *absl_nonnull stream) __asm__(
    "_ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryC1ERS3_");
void SentryInit(bool &sentry, void *absl_nonnull) { sentry = false; }
void SentryDestroy(void *absl_nonnull sentry) __asm__(
    "_ZNSt3__113basic_ostreamIcNS_11char_traitsIcEEE6sentryD1Ev");
void SentryDestroy(void *absl_nonnull) {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock::sqlite3 {

// The real one asks the payload: either answer.
bool IsStorageFailure(const absl::Status & /*status*/) {
  return dcfs::CrucibleInt8("storage failure") != 0;
}

}  // namespace bedrock::sqlite3
