// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "formal/spec_check/frame.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "formal/spec_check/model.h"
#include "pugixml.hpp"

namespace dcfs {
namespace {

using Replaced = absl::flat_hash_map<std::string_view, std::string_view>;
// The UIDs of variables.
using Variables = absl::btree_set<std::string_view>;

// What an expression says of the variables.
struct Cover {
  // Those that every branch primes or leaves unchanged.
  Variables covered;
  // For some of the others, where a branch is that does not.
  absl::btree_map<std::string_view, std::optional<Place>> lacking;
};

struct Branch {
  Cover cover;
  std::optional<Place> place;
};

// The variables an argument mentions, and its level.
using Argument = std::pair<Variables, int>;
// The arguments of the parameters in scope, by UID.
using Environment = absl::flat_hash_map<std::string_view, Argument>;

// A conjunct, a branch or a body stands where a step does, and FALSE there is a
// step that is never taken. Anywhere else an expression is a value.
enum class Position { kStep, kValue };

// An action of the next-state relation.
struct Root {
  pugi::xml_node expression;
  std::string_view action;
  std::optional<Place> place;
};

template <typename... Names>
bool IsOneOf(std::string_view name, Names... names) {
  return ((name == names) || ...);
}

bool IsApplication(pugi::xml_node node) {
  return std::string_view(node.name()) == "OpApplNode";
}

// A leaf that has no prime.
bool IsValueNode(std::string_view tag) {
  return IsOneOf(tag, "NumeralNode", "DecimalNode", "StringNode", "AtNode",
                 "OpArgNode");
}

// Whether the operands of the operator are steps if the expression is one.
bool IsStructural(std::string_view name) {
  return IsOneOf(name, "\\land", "$ConjList", "$BoundedExists",
                 "$UnboundedExists", "$BoundedForall", "$UnboundedForall");
}

bool IsDisjunction(std::string_view name) {
  return IsOneOf(name, "\\lor", "$DisjList");
}

bool IsBranching(std::string_view name) {
  return IsDisjunction(name) ||
         IsOneOf(name, "$IfThenElse", "$Case", "=>", "$SquareAct");
}

void Merge(Variables &into, const Variables &from) {
  into.insert(from.begin(), from.end());
}

// An operator is expanded with its arguments, so an action that leaves a
// variable to a helper has it covered. SANY's trees are as deep as an
// expression is nested, and no operator is expanded inside itself: so deep do
// the functions here call each other.
// NOLINTBEGIN(misc-no-recursion): the comment above.
class Frame {
 public:
  Frame(const Model &model, const Replaced &replaced)
      : model_(model), replaced_(replaced) {
    for (const auto &[name, node] : model.Declarations(kVariableKind)) {
      variables_.insert(model.scope().at(name));
    }
  }

  FrameResult Find(std::string_view name, bool temporal);

 private:
  void SetRefusal(std::string_view name, pugi::xml_node node,
                  std::string_view why) {
    refusal_ = {.name = std::string(name),
                .why = std::string(why),
                .place = model_.PlaceOf(node)};
  }

  // The status only ends the analysis; what is reported is the refusal.
  absl::Status Refuse(std::string_view name, pugi::xml_node node,
                      std::string_view why) {
    SetRefusal(name, node, why);
    return InvalidArgumentErrorBuilder() << name << ": " << why;
  }

  // The definition that the configuration has in the place of `uid`.
  std::string_view Resolved(std::string_view uid) const {
    auto found = replaced_.find(uid);
    return found == replaced_.end() ? uid : found->second;
  }

  // A branch that is never taken constrains the others no further.
  Cover Vacuous() const { return {.covered = variables_, .lacking = {}}; }

  bool IsFalse(pugi::xml_node node) const {
    if (!IsApplication(node)) return false;
    Applied applied = OperatorOf(node);
    return applied.tag == "BuiltInKindRef" &&
           model_.Name(applied.uid) == "FALSE";
  }

  Variables VariablesOf(pugi::xml_node node, const Environment &environment);
  Environment Arguments(std::string_view uid,
                        std::span<const pugi::xml_node> operands,
                        const Environment &environment,
                        std::vector<Argument> &arguments);
  Variables ExpandVariables(std::string_view uid,
                            std::span<const pugi::xml_node> operands,
                            const Environment &environment);
  absl::StatusOr<Cover> ExpandCover(std::string_view uid,
                                    std::span<const pugi::xml_node> operands,
                                    const Environment &environment,
                                    Position position);
  absl::StatusOr<Cover> StepCover(pugi::xml_node node,
                                  const Environment &environment);
  absl::StatusOr<Cover> CoverOf(pugi::xml_node node,
                                const Environment &environment,
                                Position position);
  absl::StatusOr<Cover> BuiltinCover(std::string_view name, pugi::xml_node node,
                                     const Environment &environment,
                                     Position position);
  absl::StatusOr<std::vector<Branch>> BranchesOf(
      std::string_view name, pugi::xml_node node,
      const Environment &environment);
  Cover Disjunction(std::span<const Branch> branches) const;
  std::optional<Place> PlaceOfBranch(pugi::xml_node node) const;

  std::vector<pugi::xml_node> DisjunctsOf(pugi::xml_node node) const;
  void AddRoots(pugi::xml_node node, std::string_view action,
                std::vector<Root> &roots) const;
  void AddNextActions(pugi::xml_node node, Variables &seen,
                      std::vector<pugi::xml_node> &actions) const;
  absl::Status AddGaps(const Root &root, std::vector<FrameGap> &gaps);

  const Model &model_;
  const Replaced &replaced_;
  Variables variables_;
  std::optional<FrameRefusal> refusal_;
  // What the expansion of an operator with some arguments came to.
  absl::btree_map<std::tuple<std::string_view, std::vector<Argument>>,
                  Variables>
      expanded_variables_;
  absl::btree_map<std::tuple<std::string_view, Position, std::vector<Argument>>,
                  Cover>
      expanded_covers_;
  // The operators being expanded.
  absl::btree_set<std::string_view> expanding_variables_;
  absl::btree_set<std::pair<std::string_view, Position>> expanding_covers_;
};

Variables Frame::VariablesOf(pugi::xml_node node,
                             const Environment &environment) {
  if (std::string_view(node.name()) == "LetInNode") {
    return VariablesOf(BodyOf(node), environment);
  }
  if (!IsApplication(node)) return {};
  Applied applied = OperatorOf(node);
  std::vector<pugi::xml_node> operands = OperandsOf(node);
  Variables found;
  for (pugi::xml_node operand : operands) {
    Merge(found, VariablesOf(operand, environment));
  }
  if (applied.tag == "OpDeclNodeRef") {
    if (variables_.contains(applied.uid)) found.insert(applied.uid);
  } else if (applied.tag == "FormalParamNodeRef") {
    auto argument = environment.find(applied.uid);
    if (argument != environment.end()) Merge(found, argument->second.first);
  } else if (applied.tag == "UserDefinedOpKindRef") {
    Merge(found, ExpandVariables(Resolved(applied.uid), operands, environment));
  }
  return found;
}

// The arguments of the operator `uid` applied to `operands`, in their order and
// by the parameter.
Environment Frame::Arguments(std::string_view uid,
                             std::span<const pugi::xml_node> operands,
                             const Environment &environment,
                             std::vector<Argument> &arguments) {
  for (pugi::xml_node operand : operands) {
    int level = LevelOf(operand);
    // A parameter passed on has the level of what was passed for it.
    if (IsApplication(operand)) {
      Applied applied = OperatorOf(operand);
      auto passed = environment.find(applied.uid);
      if (applied.tag == "FormalParamNodeRef" && passed != environment.end()) {
        level = passed->second.second;
      }
    }
    arguments.emplace_back(VariablesOf(operand, environment), level);
  }
  std::vector<pugi::xml_node> parameters =
      Descendants(model_.Entry(uid).child("params"), "FormalParamNodeRef");
  Environment inner;
  for (size_t i = 0; i < std::min(parameters.size(), arguments.size()); ++i) {
    inner.emplace(parameters[i].child_value("UID"), arguments[i]);
  }
  return inner;
}

Variables Frame::ExpandVariables(std::string_view uid,
                                 std::span<const pugi::xml_node> operands,
                                 const Environment &environment) {
  std::vector<Argument> arguments;
  Environment inner = Arguments(uid, operands, environment, arguments);
  std::tuple key(uid, std::move(arguments));
  auto known = expanded_variables_.find(key);
  if (known != expanded_variables_.end()) return known->second;
  // A recursive operator may name variables that only a deeper expansion
  // reaches. Without them the cover is less, which can only add findings.
  if (!expanding_variables_.insert(uid).second) return {};
  Variables found = VariablesOf(BodyOf(model_.Entry(uid)), inner);
  expanding_variables_.erase(uid);
  expanded_variables_.emplace(std::move(key), found);
  return found;
}

absl::StatusOr<Cover> Frame::ExpandCover(
    std::string_view uid, std::span<const pugi::xml_node> operands,
    const Environment &environment, Position position) {
  std::vector<Argument> arguments;
  Environment inner = Arguments(uid, operands, environment, arguments);
  std::tuple key(uid, position, std::move(arguments));
  auto known = expanded_covers_.find(key);
  if (known != expanded_covers_.end()) return known->second;
  pugi::xml_node definition = model_.Entry(uid);
  if (!expanding_covers_.emplace(uid, position).second) {
    return Refuse(model_.Name(uid), definition, "recursive operator");
  }
  ASSIGN_OR_RETURN(Cover cover, CoverOf(BodyOf(definition), inner, position));
  expanding_covers_.erase({uid, position});
  expanded_covers_.emplace(std::move(key), cover);
  return cover;
}

// The cover of an operand that is a step. A parameter there is an action that
// the caller passed, which is not followed.
absl::StatusOr<Cover> Frame::StepCover(pugi::xml_node node,
                                       const Environment &environment) {
  if (IsApplication(node)) {
    Applied applied = OperatorOf(node);
    auto argument = environment.find(applied.uid);
    if (applied.tag == "FormalParamNodeRef" && argument != environment.end() &&
        argument->second.second >= kActionLevel) {
      return Refuse(model_.Name(applied.uid), node,
                    "action passed as an argument");
    }
  }
  return CoverOf(node, environment, Position::kStep);
}

absl::StatusOr<Cover> Frame::CoverOf(pugi::xml_node node,
                                     const Environment &environment,
                                     Position position) {
  std::string_view kind = node.name();
  if (kind == "LetInNode") return CoverOf(BodyOf(node), environment, position);
  if (IsValueNode(kind)) return Cover{};
  if (!IsApplication(node)) {
    return Refuse(kind, node, absl::StrCat("unsupported ", kind));
  }
  Applied applied = OperatorOf(node);
  if (applied.tag == "FormalParamNodeRef") {
    if (OperandsOf(node).empty()) return Cover{};
    return Refuse(model_.Name(applied.uid), node, "operator parameter applied");
  }
  if (applied.tag == "UserDefinedOpKindRef") {
    std::string_view uid = Resolved(applied.uid);
    pugi::xml_node definition = model_.Entry(uid);
    if (LevelOf(definition) >= kActionLevel) {
      return ExpandCover(uid, OperandsOf(node), environment, position);
    }
    bool never = position == Position::kStep && IsFalse(BodyOf(definition));
    return never ? Vacuous() : Cover{};
  }
  if (applied.tag != "BuiltInKindRef") return Cover{};
  return BuiltinCover(model_.Name(applied.uid), node, environment, position);
}

absl::StatusOr<Cover> Frame::BuiltinCover(std::string_view name,
                                          pugi::xml_node node,
                                          const Environment &environment,
                                          Position position) {
  // A configuration that takes a step out of the model replaces it by FALSE.
  if (name == "FALSE") {
    return position == Position::kStep ? Vacuous() : Cover{};
  }
  std::vector<pugi::xml_node> operands = OperandsOf(node);
  if (IsOneOf(name, "'", "UNCHANGED")) {
    return Cover{.covered = VariablesOf(operands.front(), environment),
                 .lacking = {}};
  }
  if (IsOneOf(name, "ENABLED", "\\lnot")) return Cover{};
  if (position == Position::kStep && IsBranching(name)) {
    ASSIGN_OR_RETURN(std::vector<Branch> branches,
                     BranchesOf(name, node, environment));
    return Disjunction(branches);
  }
  bool steps = position == Position::kStep && IsStructural(name);
  Cover all;
  for (pugi::xml_node operand : operands) {
    ASSIGN_OR_RETURN(Cover cover,
                     steps ? StepCover(operand, environment)
                           : CoverOf(operand, environment, Position::kValue));
    Merge(all.covered, cover.covered);
    all.lacking.insert(cover.lacking.begin(), cover.lacking.end());
  }
  absl::erase_if(all.lacking, [&](const auto &variable) {
    return all.covered.contains(variable.first);
  });
  return all;
}

// A call is where its operator is defined.
std::optional<Place> Frame::PlaceOfBranch(pugi::xml_node node) const {
  if (IsApplication(node)) {
    Applied applied = OperatorOf(node);
    if (applied.tag == "UserDefinedOpKindRef") {
      return model_.PlaceOf(model_.Entry(Resolved(applied.uid)));
    }
  }
  return model_.PlaceOf(node);
}

absl::StatusOr<std::vector<Branch>> Frame::BranchesOf(
    std::string_view name, pugi::xml_node node,
    const Environment &environment) {
  std::optional<Place> here = model_.PlaceOf(node);
  std::vector<pugi::xml_node> steps = OperandsOf(node);
  std::vector<Branch> branches;
  if (name == "$IfThenElse") {
    steps.erase(steps.begin());
  } else if (name == "$Case") {
    for (pugi::xml_node &arm : steps) arm = OperandsOf(arm).back();
  } else if (name == "=>") {
    // Where the left side is false nothing is said.
    branches.push_back({.cover = {}, .place = here});
    steps.erase(steps.begin());
  } else if (name == "$SquareAct") {
    branches.push_back(
        {.cover = {.covered = VariablesOf(steps.back(), environment),
                   .lacking = {}},
         .place = here});
    steps.pop_back();
  }
  for (pugi::xml_node step : steps) {
    ASSIGN_OR_RETURN(Cover cover, StepCover(step, environment));
    std::optional<Place> place = PlaceOfBranch(step);
    branches.push_back(
        {.cover = std::move(cover), .place = place ? place : here});
  }
  return branches;
}

Cover Frame::Disjunction(std::span<const Branch> branches) const {
  Cover all;
  for (std::string_view variable : variables_) {
    auto covers = [&](const Branch &branch) {
      return branch.cover.covered.contains(variable);
    };
    if (std::ranges::all_of(branches, covers)) {
      all.covered.insert(variable);
      continue;
    }
    // The place to look is the first branch without a variable that another
    // has. If none has it, it is where a part of a branch is without it.
    bool anywhere = std::ranges::any_of(branches, covers);
    for (const Branch &branch : branches) {
      auto within = branch.cover.lacking.find(variable);
      if (within != branch.cover.lacking.end()) {
        all.lacking.emplace(variable, within->second);
        break;
      }
      if (anywhere && !covers(branch)) {
        all.lacking.emplace(variable, branch.place);
        break;
      }
    }
  }
  return all;
}

// The disjuncts of `node`, if it is a disjunction or an \E.
std::vector<pugi::xml_node> Frame::DisjunctsOf(pugi::xml_node node) const {
  Applied applied = OperatorOf(node);
  if (applied.tag != "BuiltInKindRef") return {};
  std::string_view name = model_.Name(applied.uid);
  std::vector<pugi::xml_node> operands = OperandsOf(node);
  if (IsDisjunction(name)) return operands;
  if (!IsOneOf(name, "$BoundedExists", "$UnboundedExists")) return {};
  // The others are the sets it ranges over.
  return {operands.front()};
}

// Adds the disjuncts of `node`, through definitions without parameters.
void Frame::AddRoots(pugi::xml_node node, std::string_view action,
                     std::vector<Root> &roots) const {
  Root root = {
      .expression = node, .action = action, .place = model_.PlaceOf(node)};
  if (!IsApplication(node)) {
    roots.push_back(std::move(root));
    return;
  }
  std::vector<pugi::xml_node> disjuncts = DisjunctsOf(node);
  for (pugi::xml_node disjunct : disjuncts) AddRoots(disjunct, action, roots);
  if (!disjuncts.empty()) return;
  Applied applied = OperatorOf(node);
  if (applied.tag == "UserDefinedOpKindRef") {
    std::string_view uid = Resolved(applied.uid);
    pugi::xml_node definition = model_.Entry(uid);
    if (LevelOf(definition) >= kActionLevel) {
      root.action = model_.Name(uid);
      if (OperandsOf(node).empty()) {
        AddRoots(BodyOf(definition), root.action, roots);
        return;
      }
      root.place = model_.PlaceOf(definition);
    }
  }
  roots.push_back(std::move(root));
}

// Adds the A of each [A]_v and <<A>>_v in a temporal formula, through the
// temporal definitions it names.
void Frame::AddNextActions(pugi::xml_node node, Variables &seen,
                           std::vector<pugi::xml_node> &actions) const {
  for (pugi::xml_node below : Descendants(node, "OpApplNode")) {
    Applied applied = OperatorOf(below);
    if (applied.tag == "BuiltInKindRef") {
      if (IsOneOf(model_.Name(applied.uid), "$SquareAct", "$AngleAct")) {
        actions.push_back(OperandsOf(below).front());
      }
    } else if (applied.tag == "UserDefinedOpKindRef") {
      std::string_view uid = Resolved(applied.uid);
      if (LevelOf(model_.Entry(uid)) == kTemporalLevel &&
          seen.insert(uid).second) {
        AddNextActions(BodyOf(model_.Entry(uid)), seen, actions);
      }
    }
  }
}
// NOLINTEND(misc-no-recursion)

absl::Status Frame::AddGaps(const Root &root, std::vector<FrameGap> &gaps) {
  ASSIGN_OR_RETURN(Cover cover, StepCover(root.expression, {}));
  for (std::string_view variable : variables_) {
    if (cover.covered.contains(variable)) continue;
    auto lacking = cover.lacking.find(variable);
    bool on_branch = lacking != cover.lacking.end();
    std::optional<Place> place = on_branch ? lacking->second : std::nullopt;
    if (!place) place = root.place;
    gaps.push_back({.action = root.action,
                    .variable = model_.Name(variable),
                    .place = place.value_or(Place{}),
                    .on_branch = on_branch});
  }
  return absl::OkStatus();
}

FrameResult Frame::Find(std::string_view name, bool temporal) {
  pugi::xml_node definition = model_.Entry(Resolved(model_.scope().at(name)));
  std::vector<pugi::xml_node> expressions = {BodyOf(definition)};
  if (temporal) {
    Variables seen;
    std::vector<pugi::xml_node> actions;
    AddNextActions(expressions.front(), seen, actions);
    expressions = std::move(actions);
  }
  FrameResult result;
  if (expressions.empty()) {
    SetRefusal(name, definition, "no [A]_v in the specification");
  }
  std::vector<Root> roots;
  for (pugi::xml_node expression : expressions) {
    AddRoots(expression, name, roots);
  }
  for (const Root &root : roots) {
    if (!AddGaps(root, result.gaps).ok()) break;
  }
  result.refusal = std::move(refusal_);
  return result;
}

}  // namespace

FrameResult FindFrameGaps(const Model &model, const Replaced &replaced,
                          std::string_view name, bool temporal) {
  return Frame(model, replaced).Find(name, temporal);
}

}  // namespace dcfs
