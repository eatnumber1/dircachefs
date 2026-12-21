// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/termination_signals.h"

#include <utility>

namespace dcfs {

TerminationSignals TerminationSignals::Install(TerminationFlag &flag) {
  return TerminationSignals(flag);
}

TerminationSignals::TerminationSignals(TerminationSignals &&other) noexcept
    : flag_(std::exchange(other.flag_, nullptr)),
      installed_(std::move(other.installed_)) {}

TerminationSignals::~TerminationSignals() = default;

}  // namespace dcfs
