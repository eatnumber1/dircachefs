// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks that hold the Python of the repository to what is left of it: what
// is new is C++ (docs/rules/style/freeze-python.md).
#ifndef DCFS_TOOLS_REPO_SHAPE_PYTHON_CHECKS_H_
#define DCFS_TOOLS_REPO_SHAPE_PYTHON_CHECKS_H_

#include <vector>

#include "groundrules/refusal.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {

// tools/repo_shape_python_files.txt lists each .py file that is no carried
// copy, and each target of py_binary and py_library: by its label, or as
// `PATH:RULE` in a macro that is given the name.
std::vector<Refusal> PythonFrozen(const SourceTree &tree);

// Nothing stands behind the block `if __name__ == "__main__":` of a Python
// file. main() has exited by then, so a test there never runs.
std::vector<Refusal> CodeAfterMain(const SourceTree &tree);

}  // namespace dcfs

#endif  // DCFS_TOOLS_REPO_SHAPE_PYTHON_CHECKS_H_
