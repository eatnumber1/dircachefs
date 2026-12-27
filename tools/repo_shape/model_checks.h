// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of tools/repo_shape_models.txt, which says what model covers each
// stateful or concurrent component.
#ifndef DCFS_TOOLS_REPO_SHAPE_MODEL_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_MODEL_CHECKS_H_

#include <string>
#include <string_view>
#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

inline constexpr std::string_view kModelsList = "tools/repo_shape_models.txt";

// The modules that the TLA+ file `text` extends, as it writes them: "Naturals,
// Json". Empty if there are none.
std::string TlaExtends(std::string_view text);

// Each component of the list has a model in formal/ and a trace spec that
// extends it, or a `gap:` line with a reason. The files that the list names
// exist, and no gap is left for a component that has both.
std::vector<Refusal> FormalModelRegistry(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_MODEL_CHECKS_H_
