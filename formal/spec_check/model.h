// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What SANY and TLC's configuration reader make of a TLA+ specification and its
// configurations, read from the document //third_party/tlaplus:sany_dump
// writes: SANY's own XML export, whose tags the names here are.
#ifndef DCFS_FORMAL_SPEC_CHECK_MODEL_H_
#define DCFS_FORMAL_SPEC_CHECK_MODEL_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "pugixml.hpp"

namespace dcfs {

// SANY's ASTConstants: the kind of a declaration.
inline constexpr int kConstantKind = 2;
inline constexpr int kVariableKind = 3;

// SANY's levels. An expression of a lower level than an action's has no prime.
inline constexpr int kStateLevel = 1;
inline constexpr int kActionLevel = 2;
inline constexpr int kTemporalLevel = 3;

struct Place {
  std::string file;
  int line = 0;
};

// An entry of a configuration: `INVARIANT Inv` has the kind "invariant" and
// the name, `C = 1` the kind "constant", the name and the value, `Op <- Other`
// the kind "override".
struct ConfigEntry {
  std::string_view kind;
  std::string_view name;
  std::string_view value;
};

// The operator an OpApplNode applies: the tag of the reference to it, which
// says what sort of operator it is, and its UID.
struct Applied {
  std::string_view tag;
  std::string_view uid;
};
Applied OperatorOf(pugi::xml_node application);

std::vector<pugi::xml_node> OperandsOf(pugi::xml_node application);

// The expression that a definition or a LET is.
pugi::xml_node BodyOf(pugi::xml_node definition);

int LevelOf(pugi::xml_node expression);

// `node` and every node below it that has the tag, in their order.
std::vector<pugi::xml_node> Descendants(pugi::xml_node node,
                                        std::string_view tag);

// Its views and nodes are the document's, which it owns.
class Model {
 public:
  // `files` has the path of the file of each module that is not TLC's own, by
  // the module's name.
  static absl::StatusOr<Model> Parse(
      std::string_view document,
      absl::btree_map<std::string, std::string> files);

  const absl::btree_map<std::string, std::string> &files() const {
    return files_;
  }
  // Every symbol, by its UID.
  const absl::btree_map<std::string_view, pugi::xml_node> &entries() const {
    return entries_;
  }
  // The UID of each name that the root module can use: its own and those of the
  // modules it extends.
  const absl::btree_map<std::string_view, std::string_view> &scope() const {
    return scope_;
  }

  pugi::xml_node Entry(std::string_view uid) const { return entries_.at(uid); }
  std::string_view Name(std::string_view uid) const;
  // The module that defines the symbol, or nothing for a builtin.
  std::string_view Module(std::string_view uid) const;
  // Where a node is, if it is in a module.
  std::optional<Place> PlaceOf(pugi::xml_node node) const;

  // The names and nodes of the declarations of a kind in the scope.
  std::vector<std::pair<std::string_view, pugi::xml_node>> Declarations(
      int kind) const;
  // The definition of `name` in the scope; a null node if there is none.
  pugi::xml_node Definition(std::string_view name) const;

  // The configuration read from `file`.
  std::vector<ConfigEntry> ConfigEntries(std::string_view file) const;
  // The line of the first token `name` in it, or 0.
  int ConfigLine(std::string_view file, std::string_view name) const;

 private:
  Model(absl_nonnull std::unique_ptr<pugi::xml_document> document,
        absl::btree_map<std::string, std::string> files)
      : document_(std::move(document)), files_(std::move(files)) {}

  pugi::xml_node Config(std::string_view file) const;

  absl_nonnull std::unique_ptr<pugi::xml_document> document_;
  absl::btree_map<std::string, std::string> files_;
  absl::btree_map<std::string_view, pugi::xml_node> entries_;
  absl::btree_map<std::string_view, std::string_view> scope_;
};

}  // namespace dcfs

#endif  // DCFS_FORMAL_SPEC_CHECK_MODEL_H_
