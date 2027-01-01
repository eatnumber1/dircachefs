// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of dcfs's steps with hidden names (hidden_step_stubs.cc) keep
// for their harness (harness_hidden_step.cc): what three names hold on an NFS
// server, and what dcfs knows of them.
#ifndef TOOLS_PARSER_PROOF_HIDDEN_STEP_GHOST_H_
#define TOOLS_PARSER_PROOF_HIDDEN_STEP_GHOST_H_

#include <cstdint>
#include <optional>
#include <string_view>

#include "absl/base/nullability.h"
#include "bedrock/credentials.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The directory of the file that loses its name. Chosen, as each number here:
// any that tells it from the others.
inline constexpr InodeId kDirectory = 3;
// The other directory that a rename may be from. Chosen.
inline constexpr InodeId kOtherDirectory = 4;
// The file's nodeid. Chosen.
inline constexpr InodeId kFile = 7;
// The file's inode number. Chosen.
inline constexpr uint64_t kFileIno = 70;
// The inode number of kDirectory. Chosen.
inline constexpr uint64_t kDirectoryIno = 30;
// The directory's modification time on the server, that of a program's change,
// in seconds. Chosen.
inline constexpr int64_t kTimeOfPrograms = 5;
// The name that it loses, its hidden one, both in kDirectory, and the one that
// a rename is from.
inline constexpr std::string_view kName = "a";
inline constexpr std::string_view kHiddenName = "h";
inline constexpr std::string_view kSourceName = "b";

enum class Holds : uint8_t { kNothing, kTheFile, kTheOther };

// How the first try to take the name from a replaced file ends, unless an error
// ends it.
enum class Taking : uint8_t { kDone, kNotDone, kNotNoted };

struct HiddenSteps {
  // What the run is of, any of them: a run for each takes less time than one
  // for all.
  std::optional<Taking> taking;
  // What the names hold on the server.
  Holds at_name = Holds::kTheFile;
  Holds at_hidden = Holds::kNothing;
  Holds at_source = Holds::kTheOther;
  // How many calls that change them were made, and the errno of the last one of
  // the caller's, 0 if it was told to be done.
  int calls = 0;
  int told = 0;
  // Whether the server refused to give the file a hidden name.
  bool hiding_refused = false;
  // Whether the last such refusal was of a link, after which nothing else is
  // tried.
  bool link_refused = false;
  // Whether the file ever had a hidden name.
  bool was_hidden = false;
  // Whether the server said that there is no hidden name to remove.
  bool said_gone = false;
  // Whether the server has no `kDirectory` any more, nor a name in it. A client
  // that still has it in memory may open it all the same.
  bool directory_gone = false;
  // Whether dcfs was told so for certain, by OpenNode or IsGoneOnServer, and
  // whether the last OpenNode said that it may be so.
  bool told_gone = false;
  bool may_be_gone = false;
  // Whether a step that asks, of any kind, failed, and whether one was tried.
  bool asking_failed = false;
  bool asked = false;
  // Whether a step that asks the server, opens a directory or reads the
  // database failed after the first such call.
  bool could_not_ask = false;
  // Whether what the client has of the names in each directory may be from
  // before a call that it was told failed.
  bool may_be_old = false;
  bool source_may_be_old = false;

  // What dcfs is given.
  const Credentials *absl_nullable caller = nullptr;
  InodeId source_directory = kOtherDirectory;
  uint32_t links = 1;
  bool opened_by_name = false;
  // Whether another file is to get the name.
  bool is_replaced = false;
  // Whether the hidden name is to move to `kSourceName` in `source_directory`,
  // which is then its other hidden name.
  bool moves = false;

  // What dcfs knows: the directory's note for a later run, durable or not, the
  // hidden name, whether that is in doubt or waits, and the directory's time.
  bool noted = false;
  bool noted_durably = false;
  bool note_failed = false;
  bool known = false;
  bool doubted = false;
  bool waits = false;
  // The other hidden name of a move, as those two.
  bool moved_known = false;
  bool moved_doubted = false;
  // The name was taken from the file, and is noted to be given back.
  bool taken = false;
  bool taking_failed = false;
  bool time_kept = false;
  bool time_was_kept = false;
  bool times_are_none = false;
  // Whether the kept time is in HiddenFiles too, whose own functions give it
  // back.
  bool time_is_given_back = false;
  // The directory's modification time on the server, and what is noted of the
  // directory before that is changed.
  int64_t directory_time = kTimeOfPrograms;
  bool directory_marked = false;
  bool directory_unknown = false;
  bool time_was_put = false;
  // Whether a Mutation is held.
  bool mutation_held = false;
  // Whether the step begins its change itself, as the two that settle do. Of
  // the others the caller has the Mutation.
  bool settles = false;
  // Whether the name that was taken goes back inside another request, so that
  // a Mutation of the directory and the file is to be held at that rename, not
  // the guards of the directory alone; and whether such a Mutation could not be
  // begun.
  bool gives_back_in_a_request = false;
  bool begin_failed = false;
  // Whether a change of dcfs's own was noted for the next sync.
  bool change_noted = false;

  bool as_caller = false;
  // How many descriptors are open.
  int open = 0;
};
extern HiddenSteps g_hidden __asm__("proof_hidden_steps");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_HIDDEN_STEP_GHOST_H_
