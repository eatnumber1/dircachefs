// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// LLVM 23 writes a record into every module that crux-llvm 0.12 refuses: the
// list of its globals' GUIDs (MODULE_CODE_GUIDLIST, 20), which only a link
// across modules reads. crux-llvm skips a module's hash (MODULE_CODE_HASH, 17),
// a record of numbers like this one, so the module gets the list under that
// code. crux-llvm's own next release skips the list under its own.
#ifndef DCFS_BEDROCK_PROOF_GUID_LIST_H_
#define DCFS_BEDROCK_PROOF_GUID_LIST_H_

#include <string>

#include "absl/status/statusor.h"

namespace bedrock {

// `bitcode` with the code of its GUID list changed to that of a hash, and no
// other bit changed. FailedPrecondition if it has no such list. The list is the
// first place with the bits of its definition: constants and code, which come
// after it, can hold the same bits by chance. If something before it did, the
// list would stay, and crux-llvm would refuse the module.
absl::StatusOr<std::string> HideGuidList(std::string bitcode);

}  // namespace bedrock

#endif  // DCFS_BEDROCK_PROOF_GUID_LIST_H_
