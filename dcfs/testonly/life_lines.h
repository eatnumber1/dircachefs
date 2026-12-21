// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_LIFE_LINES_H_
#define DCFS_TESTONLY_LIFE_LINES_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "dcfs/protocol_events.h"

namespace dcfs {

// The text of a nodeid's lifetime trace (formal/LifetimeTrace.tla;
// formal/README.md, "Trace validation of nodeids"), in one place, so that
// every writer of these lines spells them as the trace spec reads them: the
// recorder (trace_recorder.cc) for the daemon's runs.

// `s` as a JSON string literal.
std::string JsonStr(std::string_view s);
// `b` as a JSON literal.
std::string_view JsonBool(bool b);

// What DirCacheFS keeps for a nodeid, as a line's "st" spells it: its
// "lk", "rec", "wr" and "refs" (the row's fields follow: LifeRowJson).
std::string KeptJson(const Lifetime &kept);
// The row's fields of a line's "st": whether the nodeid has a row, and
// whether its nlink column is 0.
std::string LifeRowJson(bool row, bool nl0);

// A step's event name and its own fields (each with its leading comma),
// as the trace spec's actions read them; `via` is a kLookup's (LINK,
// LOOKUP of "." or "..", or by a name: "link", "dot", "lookup").
struct LifeEvent {
  std::string ev;
  std::string fields;
};
LifeEvent LifeStepEvent(LifetimeStep step, uint64_t arg, std::string_view via);

// One line, `DCFS-LIFE <trace> <id> {"i":<i>,"c":<cause>,"ev":<ev><fields>}`
// with its newline; `fields` as LifeStepEvent's.
std::string LifeLineText(std::string_view trace, Ino id, int64_t i,
                         std::string_view cause, std::string_view ev,
                         std::string_view fields);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_LIFE_LINES_H_
