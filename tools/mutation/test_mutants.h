// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Mutants for the tests of this package.
#ifndef DCFS_TOOLS_MUTATION_TEST_MUTANTS_H_
#define DCFS_TOOLS_MUTATION_TEST_MUTANTS_H_

#include <string>
#include <vector>

#include "tools/mutation/mutant_record.h"

namespace dcfs {

struct MutantSpec {
  std::string file = "dcfs/a.cc";
  std::string function = "f";
  int line = 1;
  std::string operator_name = "relational";
  std::string op = {};  // operator_name if empty
  std::string before = "<";
  std::string after = "<=";
  int nth = 1;
};

// Its text begins at the byte 10 * line.
PlannedMutant TestMutant(const MutantSpec &spec);

// One of drop-branch in the library //dcfs:a.
PlannedMutant TestDropBranch(int line);

// Eight lines of each of the functions a and b, with a mutant of each of three
// operators on every line.
std::vector<PlannedMutant> TestMutantsOfTwoFunctions();

std::vector<std::string> KeysOf(const std::vector<PlannedMutant> &mutants);
std::vector<int> IdsOf(const std::vector<PlannedMutant> &mutants);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_TEST_MUTANTS_H_
