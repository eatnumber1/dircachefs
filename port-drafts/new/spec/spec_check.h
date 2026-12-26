// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Mechanical checks of a TLA+ model, over what SANY and TLC's configuration
// reader make of each module and configuration, never over their text:
//
// - constants: a configuration gives every constant a value.
// - frame: every action primes or leaves unchanged every variable, on every
//   branch (frame.h).
// - properties: every name in a configuration is defined, and every invariant
//   and temporal property is in some configuration, unless a definition that
//   some configuration reaches uses it.
//
// What a check cannot read is a finding (read, or frame), never a pass.
#ifndef DCFS_FORMAL_SPEC_CHECK_SPEC_CHECK_H_
#define DCFS_FORMAL_SPEC_CHECK_SPEC_CHECK_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "formal/spec_check/subsumed_runs.h"
#include "formal/spec_check/tlc_runs.h"

namespace dcfs {

struct SpecFinding {
  std::string check;
  std::string file;
  int line = 0;
  // The constant, variable, definition or file at fault.
  std::string name;
  std::string message;
};
std::string FormatSpecFinding(const SpecFinding &finding);

struct SpecsRead {
  // What the checks find, each finding once.
  std::vector<SpecFinding> findings;
  // The runs whose files could be read.
  std::vector<ConfiguredRun> runs;
};

// Reads the files of the runs and checks them. `sany_dump` is the absolute
// path of //third_party/tlaplus:sany_dump and `work` that of an empty
// directory. What the program refuses to read is a finding.
absl::StatusOr<SpecsRead> CheckSpecs(
    std::string_view sany_dump, std::string_view work,
    std::span<const TlcRun> runs);

}  // namespace dcfs

#endif  // DCFS_FORMAL_SPEC_CHECK_SPEC_CHECK_H_
