// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_prompt.h"

#include <string>
#include <string_view>

#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

std::string WorkerPrompt(std::string_view brief, RunMode mode) {
  (void)mode;
  return std::string(brief);
}

}  // namespace dcfs::foreman
