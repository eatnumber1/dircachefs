# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Mechanical checks of the TLA+ model (plan step 12.27, items 1 to 3).

Each check reads what SANY and TLC's own configuration reader make of a
module and its .cfg (//third_party/tlaplus:sany_dump: SANY's XML export of
the semantic tree and TLC's ModelConfig), never the TLA+ text:

- constants: every CONSTANT the module declares, or a module it extends
  declares, is assigned (`=`) or replaced (`<-`) by the configuration.
- frame: every action of the next-state relation primes or lists in
  UNCHANGED every variable, on every branch.
- properties: every name a configuration uses is defined, and every
  invariant and temporal property defined (a definition without parameters,
  of level 1 or 3, that no definition a configuration reaches uses) is named
  by some configuration.

What a check cannot read is a finding that names it (`read`, or `frame` for
an action it does not model), never a pass. FALSE is a step that is never
taken only where a step stands (a conjunct, a branch, a body reached from
an action); anywhere else it is a value.
"""

import concurrent.futures
import dataclasses
import multiprocessing
import os
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

# SANY's ASTConstants: the kinds of an OpDeclNode.
_CONSTANT_KIND = 2
_VARIABLE_KIND = 3

# SANY's levels: a state predicate and a temporal formula.
_PROPERTY_LEVELS = (1, 3)
# An action (it primes) is level 2 or more; below it no prime occurs.
_ACTION_LEVEL = 2

# The configuration entries that name one definition each.
_DEFINITION_ENTRIES = (
    "invariant", "property", "constraint", "action_constraint", "init",
    "next", "specification", "view", "symmetry", "type", "type_constraint")

# The operators whose operands are actions when the expression is one.
_STRUCTURAL = ("\\land", "$ConjList", "$BoundedExists", "$UnboundedExists",
               "$BoundedForall", "$UnboundedForall")

# Operators whose value is never a Boolean: a definition that is one of them
# is a helper (a tuple of variables), not a property.
_NON_BOOLEAN = ("$Tuple", "$SetEnumerate", "$RcdConstructor",
                "$FcnConstructor")

# Leaves of an expression that hold no prime.
_VALUE_NODES = ("NumeralNode", "DecimalNode", "StringNode", "AtNode",
                "OpArgNode")


@dataclasses.dataclass(frozen=True)
class Pair:
    """One TLC run: the root module, its configuration, the other modules."""
    spec: str
    config: str
    srcs: tuple = ()


@dataclasses.dataclass(frozen=True)
class Finding:
    """What a check found: `name` is the constant, variable, definition or
    file at fault, and `line` its place in `file`."""
    check: str
    file: str
    line: int
    name: str
    message: str

    def __str__(self):
        return "%s:%d: [%s] %s" % (self.file, self.line, self.check,
                                   self.message)


class Unreadable(Exception):
    """A construct the frame analysis does not model."""

    def __init__(self, name, element, why):
        super().__init__(why)
        self.name = name
        self.element = element
        self.why = why


def _text(element, path):
    return element.find(path).text


class Model:
    """The semantic tree SANY built, from SanyDump's document."""

    def __init__(self, document, files):
        """`files` maps a module's name to the path of its file."""
        self.files = files
        self.root_module = _text(document, "modules/RootModule")
        self.entries = {_text(e, "UID"): e[1]
                        for e in document.find("modules/context")}
        self.configs = {c.get("file"): c for c in document.find("configs")}
        root = next(e for e in self.entries.values()
                    if e.tag == "ModuleNode"
                    and _text(e, "uniquename") == self.root_module)
        # What the root module can name: its own declarations and
        # definitions and those of the modules it extends.
        self.scope = {}
        for ref in root:
            if ref.tag in ("OpDeclNodeRef", "UserDefinedOpKindRef"):
                uid = _text(ref, "UID")
                self.scope[self.name(uid)] = uid
        self.loaded = {_text(e, "uniquename") for e in self.entries.values()
                       if e.tag == "ModuleNode"}

    def name(self, uid):
        return _text(self.entries[uid], "uniquename")

    def place(self, element):
        """(file, line) of an element with a location, else None."""
        location = element.find("location")
        if location is None:
            return None
        module = _text(location, "filename")
        return (self.files.get(module, module + ".tla"),
                int(_text(location, "line/begin")))

    def declarations(self, kind):
        """(name, element) of the root's declarations of this kind."""
        found = []
        for name, uid in self.scope.items():
            element = self.entries[uid]
            if element.tag == "OpDeclNode" and int(
                    _text(element, "kind")) == kind:
                found.append((name, element))
        return found

    def definition(self, name):
        """The element of a definition the root module can name, or None."""
        element = self.entries.get(self.scope.get(name))
        return element if element is not None and (
            element.tag == "UserDefinedOpKind") else None


def _body(definition):
    """The expression a definition's <body> wraps."""
    return definition.find("body")[0]


def _operator(node):
    """(tag, uid) of the reference an OpApplNode applies."""
    ref = node.find("operator")[0]
    return ref.tag, _text(ref, "UID")


class Frame:
    """Which variables an action primes or leaves unchanged on every branch.

    A cover is (covered, lacking): the variables every branch covers, and for
    some of the others the place of a branch that lacks them. A conjunction
    unions its operands' covers; a disjunction, IF, CASE, `=>` and `[A]_v`
    intersect them. Operators are expanded with their arguments, so an action
    that leaves a variable to a helper operator is covered.
    """

    def __init__(self, model, replaced):
        """`replaced` maps the uid of a definition to that of the definition
        the configuration replaces it with."""
        self.model = model
        self.replaced = replaced
        self.variables = frozenset(
            model.scope[name] for name, _ in model.declarations(
                _VARIABLE_KIND))
        self.memo = {}
        self.active = []

    def _builtin(self, uid):
        return _text(self.model.entries[uid], "uniquename")

    def variables_of(self, node, env):
        """The variables an expression mentions."""
        if node.tag == "LetInNode":
            return self.variables_of(node.find("body")[0], env)
        if node.tag != "OpApplNode":
            return frozenset()
        tag, uid = _operator(node)
        operands = list(node.find("operands"))
        found = frozenset().union(
            *(self.variables_of(o, env) for o in operands))
        if tag == "OpDeclNodeRef":
            return found | ({uid} & self.variables)
        if tag == "FormalParamNodeRef":
            return found | env.get(uid, (frozenset(), 0))[0]
        if tag == "UserDefinedOpKindRef":
            uid = self.replaced.get(uid, uid)
            return found | self._expand("variables", uid, operands, env)
        return found

    def _level(self, operand, env):
        """The level of an argument: a parameter forwarded has the level of
        what the caller passed for it."""
        if operand.tag == "OpApplNode":
            tag, uid = _operator(operand)
            if tag == "FormalParamNodeRef" and uid in env:
                return env[uid][1]
        return int(_text(operand, "level"))

    def _expand(self, mode, uid, operands, env):
        """The result of `mode` ("variables", or "action" and "value" for the
        cover of a body in an action position or in a value) on the body of
        operator `uid` applied to `operands`, expressions of the caller's, in
        `env`: parameter -> (variables the argument mentions, its level)."""
        definition = self.model.entries[uid]
        params = [_text(p, "UID") for p in definition.find("params").iter(
            "FormalParamNodeRef")]
        args = tuple((self.variables_of(o, env), self._level(o, env))
                     for o in operands)
        key = (mode, uid, args)
        if key in self.memo:
            return self.memo[key]
        if (mode, uid) in self.active:
            if mode == "variables":
                # A recursive value operator may name variables only a
                # deeper expansion reaches, which this leaves out: the
                # cover is smaller, which can only add findings.
                return frozenset()
            raise Unreadable(self.model.name(uid), definition,
                             "recursive operator")
        self.active.append((mode, uid))
        body = _body(definition)
        inner = dict(zip(params, args))
        result = (self.variables_of(body, inner) if mode == "variables"
                  else self.cover(body, inner, mode == "action"))
        self.active.pop()
        self.memo[key] = result
        return result

    def action(self, node, env):
        """The cover of an operand in an action position (a conjunct, a
        branch, a body): a parameter there is an action the caller passed,
        which this analysis does not follow. Anywhere else a parameter is a
        value, and a value primes nothing."""
        if node.tag == "OpApplNode":
            tag, uid = _operator(node)
            if (tag == "FormalParamNodeRef"
                    and env.get(uid, (None, 0))[1] >= _ACTION_LEVEL):
                raise Unreadable(self.model.name(uid), node,
                                 "action passed as an argument")
        return self.cover(node, env, True)

    def cover(self, node, env, act=False):
        """The cover of an expression; `act` says it stands where a step
        does, so that FALSE is a step never taken rather than a value."""
        if node.tag == "LetInNode":
            return self.cover(node.find("body")[0], env, act)
        if node.tag in _VALUE_NODES:
            return (frozenset(), {})
        if node.tag != "OpApplNode":
            raise Unreadable(node.tag, node, "unsupported " + node.tag)
        tag, uid = _operator(node)
        operands = list(node.find("operands"))
        if tag == "FormalParamNodeRef":
            if operands:
                raise Unreadable(self.model.name(uid), node,
                                 "operator parameter applied")
            return (frozenset(), {})
        if tag == "UserDefinedOpKindRef":
            uid = self.replaced.get(uid, uid)
            definition = self.model.entries[uid]
            if int(_text(definition, "level")) < _ACTION_LEVEL:
                return self._vacuous() if act and self._is_false(
                    _body(definition)) else (frozenset(), {})
            return self._expand("action" if act else "value", uid, operands,
                                env)
        if tag != "BuiltInKindRef":
            return (frozenset(), {})
        return self._builtin_cover(self._builtin(uid), node, operands, env,
                                   act)

    def _vacuous(self):
        """The cover of a branch that can never be taken: all of them, so
        that it constrains the intersection of its siblings no further."""
        return (self.variables, {})

    def _is_false(self, node):
        if node.tag != "OpApplNode":
            return False
        tag, uid = _operator(node)
        return tag == "BuiltInKindRef" and self._builtin(uid) == "FALSE"

    def _builtin_cover(self, name, node, operands, env, act):
        if name == "FALSE":
            # Config shortcuts replace a step by FALSE (MC.tla's
            # NoCacheDurable): TLC never takes the branch. As a value
            # (`b' = FALSE`) it is no step.
            return self._vacuous() if act else (frozenset(), {})
        if name in ("'", "UNCHANGED"):
            return (self.variables_of(operands[0], env), {})
        if name in ("ENABLED", "\\lnot"):
            return (frozenset(), {})
        if act and name in ("\\lor", "$DisjList", "$IfThenElse", "$Case",
                            "=>", "$SquareAct"):
            return self._disjunction(self._branches(name, node, operands,
                                                    env))
        if act and name in _STRUCTURAL:
            covers = [self.action(o, env) for o in operands]
        else:
            covers = [self.cover(o, env) for o in operands]
        covered = frozenset().union(*(c[0] for c in covers))
        lacking = {}
        for _, part in covers:
            for variable, place in part.items():
                if variable not in covered:
                    lacking.setdefault(variable, place)
        return (covered, lacking)

    def _where(self, node):
        """Where a branch is: a call is its operator's definition."""
        if node.tag == "OpApplNode":
            tag, uid = _operator(node)
            if tag == "UserDefinedOpKindRef":
                return self.model.place(
                    self.model.entries[self.replaced.get(uid, uid)])
        return self.model.place(node)

    def _branches(self, name, node, operands, env):
        """[(cover, place)] of the branches of a disjunction-like node."""
        here = self.model.place(node)
        silent = ((frozenset(), {}), here)
        if name == "$IfThenElse":
            nodes = operands[1:]
        elif name == "$Case":
            nodes = [list(arm.find("operands"))[-1] for arm in operands]
        elif name == "=>":
            return [silent, (self.action(operands[1], env),
                             self._where(operands[1]) or here)]
        elif name == "$SquareAct":
            return [(self.action(operands[0], env),
                     self._where(operands[0]) or here),
                    ((self.variables_of(operands[1], env), {}), here)]
        else:
            nodes = operands
        return [(self.action(n, env), self._where(n) or here) for n in nodes]

    def _disjunction(self, branches):
        covered = frozenset.intersection(*(c[0] for c, _ in branches))
        anywhere = frozenset().union(*(c[0] for c, _ in branches))
        lacking = {}
        for variable in self.variables - covered:
            # The first branch that lacks a variable another covers is where
            # to look; if none covers it, the branch's own witness, if any.
            for (branch_covered, branch_lacking), place in branches:
                if variable in anywhere and variable not in branch_covered:
                    lacking[variable] = branch_lacking.get(variable, place)
                    break
                if variable in branch_lacking:
                    lacking[variable] = branch_lacking[variable]
                    break
        return (covered, lacking)

    def roots(self, node, name):
        """[(expression, action name, place)] of the actions in `node`: its
        disjuncts, through definitions without parameters."""
        if node.tag == "OpApplNode":
            tag, uid = _operator(node)
            operands = list(node.find("operands"))
            if tag == "BuiltInKindRef":
                builtin = self._builtin(uid)
                if builtin in ("\\lor", "$DisjList"):
                    return [r for o in operands for r in self.roots(o, name)]
                if builtin in ("$BoundedExists", "$UnboundedExists"):
                    return self.roots(operands[0], name)
            if tag == "UserDefinedOpKindRef":
                uid = self.replaced.get(uid, uid)
                definition = self.model.entries[uid]
                if int(_text(definition, "level")) >= _ACTION_LEVEL:
                    name = self.model.name(uid)
                    if not operands:
                        return self.roots(_body(definition), name)
                    return [(node, name, self.model.place(definition))]
        return [(node, name, self.model.place(node))]

    def next_actions(self, node, seen):
        """The actions A of the `[A]_v` in a temporal formula, through the
        temporal definitions it names."""
        found = []
        for sub in node.iter("OpApplNode"):
            tag, uid = _operator(sub)
            if tag == "BuiltInKindRef" and self._builtin(uid) in (
                    "$SquareAct", "$AngleAct"):
                found.append(list(sub.find("operands"))[0])
            elif tag == "UserDefinedOpKindRef":
                uid = self.replaced.get(uid, uid)
                if (uid in seen or int(_text(
                        self.model.entries[uid], "level")) != 3):
                    continue
                seen.add(uid)
                found += self.next_actions(_body(self.model.entries[uid]),
                                           seen)
        return found


def _config_names(config):
    """[(entry, name, value)] of a configuration element."""
    return [(e.tag, e.get("name"), e.get("value")) for e in config
            if e.tag != "token"]


def _line_of(config, name):
    """The line of the first token of a configuration that is `name`."""
    for token in config.iter("token"):
        if token.text == name:
            return int(token.get("line"))
    return 0


@dataclasses.dataclass
class PairResult:
    """What one pair contributes: its own findings and, for the check of
    orphans across all pairs, which definitions it used and named."""
    findings: list
    named: set
    used: set
    candidates: dict


def _constants(model, pair, config, findings):
    assigned = {name for tag, name, _ in _config_names(config)
                if tag in ("constant", "override")}
    for name, element in model.declarations(_CONSTANT_KIND):
        if name not in assigned:
            file, line = model.place(element)
            findings.append(Finding(
                "constants", file, line, name,
                "constant %s is assigned by neither `=` nor `<-` in %s; "
                "fix: assign it a value in that configuration, or remove "
                "the constant from the spec; see "
                "docs/rules/style/tla-conventions.md" %
                (name, pair.config)))


def _names(model, pair, config, findings):
    """Every name the configuration uses is defined (or declared)."""

    def missing(name, what):
        findings.append(Finding(
            "properties", pair.config, _line_of(config, name), name,
            "%s names %s, which %s; fix: declare or define it in the spec's "
                "modules, or remove the name from the configuration; see "
                "docs/rules/style/tla-conventions.md"
                % (pair.config, name, what)))

    constants = {name for name, _ in model.declarations(_CONSTANT_KIND)}
    for tag, name, value in _config_names(config):
        if tag == "constant" and name not in constants:
            missing(name, "no module declares as a constant")
        elif tag == "override":
            if name not in model.scope:
                missing(name, "no module defines")
            if model.definition(value) is None:
                missing(value, "no module defines")
        elif tag in _DEFINITION_ENTRIES:
            definition = model.definition(name)
            if definition is None:
                missing(name, "no module defines")
            elif int(_text(definition, "arity")) != 0:
                missing(name, "takes arguments, so cannot be %s" % tag)
        elif tag != "constant":
            findings.append(Finding(
                "read", pair.config, _line_of(config, name), name,
                "%s uses %s (%s), which the checks do not read; fix: remove "
                "that entry from the configuration; see "
                "docs/rules/style/tla-conventions.md" %
                (pair.config, name, tag)))


def _replacements(model, config):
    """The uid of each definition the configuration replaces (`<-`) -> the
    uid of the definition it is replaced with."""
    overrides = {name: value for tag, name, value in _config_names(config)
                 if tag == "override"}
    return {model.scope[name]: model.scope[value]
            for name, value in overrides.items()
            if model.definition(name) is not None
            and model.definition(value) is not None}


def _frame(model, replaced, pair, config, findings):
    frame = Frame(model, replaced)

    def resolved(name):
        uid = model.scope[name]
        return model.entries[replaced.get(uid, uid)]

    entries = {tag: name for tag, name, _ in _config_names(config)
               if tag in ("next", "specification")}
    try:
        if any(model.definition(n) is None for n in entries.values()):
            return  # _names reports it
        if "next" in entries:
            definition = resolved(entries["next"])
            roots = frame.roots(_body(definition), entries["next"])
        elif "specification" in entries:
            definition = resolved(entries["specification"])
            actions = frame.next_actions(_body(definition), set())
            if not actions:
                raise Unreadable(entries["specification"], definition,
                                 "no [A]_v in the specification")
            roots = [r for a in actions
                     for r in frame.roots(a, entries["specification"])]
        else:
            return
        for expression, action, place in roots:
            covered, lacking = frame.action(expression, {})
            for uid in sorted(frame.variables - covered):
                name = model.name(uid)
                file, line = lacking.get(uid) or place
                findings.append(Finding(
                    "frame", file, line, name,
                    "action %s does not prime %s or list it in UNCHANGED%s; "
                    "fix: prime it in that action, or list it in its "
                    "UNCHANGED" %
                    (action, name, " on this branch" if uid in lacking
                     else "")))
    except Unreadable as e:
        file, line = model.place(e.element) or (pair.spec, 0)
        findings.append(Finding(
            "frame", file, line, e.name,
            "the frame analysis cannot read %s: %s" % (e.name, e.why)))


def _is_non_boolean(model, expression):
    if expression.tag != "OpApplNode":
        return expression.tag in _VALUE_NODES
    tag, uid = _operator(expression)
    return tag == "BuiltInKindRef" and model.name(uid) in _NON_BOOLEAN


def _candidates(model):
    """{(module, name): line} of the definitions in the user's modules that
    are invariants or temporal properties if anything checks them."""
    candidates = {}
    for uid, element in model.entries.items():
        if element.tag != "UserDefinedOpKind":
            continue
        name = model.name(uid)
        if ("!" not in name and int(_text(element, "arity")) == 0
                and int(_text(element, "level")) in _PROPERTY_LEVELS
                and not _is_non_boolean(model, _body(element))
                and _module(model, uid) in model.files):
            candidates[(_module(model, uid), name)] = model.place(element)[1]
    return candidates


def _key(model, name):
    """(module, name) of the definition a name denotes in the root module,
    or None."""
    uid = model.scope.get(name)
    if uid is None or model.entries[uid].find("location") is None:
        return None
    return (_module(model, uid), model.name(uid))


def _reachable(model, replaced, config):
    """The (module, name) of every definition the configuration's entries
    reach, through definitions with its replacements applied: a definition
    only a definition nothing reaches uses is not used."""
    todo = []
    for tag, name, _ in _config_names(config):
        if tag in _DEFINITION_ENTRIES and name in model.scope:
            todo.append(model.scope[name])
    seen = set()
    while todo:
        uid = todo.pop()
        uid = replaced.get(uid, uid)
        if uid in seen or model.entries[uid].tag != "UserDefinedOpKind":
            continue
        seen.add(uid)
        todo += [_text(ref, "UID") for ref in
                 model.entries[uid].find("body").iter("UserDefinedOpKindRef")]
    return {(_module(model, uid), model.name(uid)) for uid in seen}


def _module(model, uid):
    return _text(model.entries[uid], "location/filename")


def _read_error(pair, stderr):
    """The finding for a pair SANY or TLC's reader rejected."""
    # SANY reports its errors only as text on stderr (no structured form),
    # so the module and line of a rejection are read from the message.
    text = stderr.decode("utf-8", "replace")
    if "configuration reader rejected" in text:
        file = pair.config
    else:
        file = pair.spec
        module = re.search(r"of module (\w+)", text)
        if module:
            file = next((p for p in pair.srcs if os.path.basename(p) ==
                         module.group(1) + ".tla"), file)
    line = re.search(r"\bline (\d+)", text)
    message = [l for l in text.splitlines()
               if l and not l.startswith(("Parsing", "Semantic proc"))]
    return Finding("read", file, int(line.group(1)) if line else 0,
                   os.path.basename(file),
                   "cannot be read: " + " | ".join(message[:6]))


def analyze_pair(sany_dump, pair):
    """Runs the checks of one pair; the tool's rejection is a finding."""
    with tempfile.TemporaryDirectory() as work:
        for path in (pair.spec, *pair.srcs, pair.config):
            shutil.copy(path, os.path.join(work, os.path.basename(path)))
        os.mkdir(os.path.join(work, "tmp"))
        process = subprocess.run(
            [os.path.abspath(sany_dump), os.path.basename(pair.spec),
             os.path.basename(pair.config)],
            cwd=work, env=dict(os.environ, TMPDIR=os.path.join(work, "tmp")),
            capture_output=True, check=False)
    if process.returncode != 0:
        return PairResult([_read_error(pair, process.stderr)], set(), set(),
                          {})
    files = {os.path.basename(p)[:-len(".tla")]: p
             for p in (pair.spec, *pair.srcs)}
    model = Model(ET.fromstring(process.stdout), files)
    config = model.configs[os.path.basename(pair.config)]
    findings = []
    replaced = _replacements(model, config)
    _constants(model, pair, config, findings)
    _names(model, pair, config, findings)
    _frame(model, replaced, pair, config, findings)
    # What the configuration names: its entries and both sides of each `<-`.
    named = {_key(model, n) for tag, name, value in _config_names(config)
             if tag in _DEFINITION_ENTRIES or tag == "override"
             for n in (name, value) if n}
    named.discard(None)
    return PairResult(findings, named, _reachable(model, replaced, config),
                      {k: (v, files[k[0]])
                       for k, v in _candidates(model).items()})


def check(pairs, sany_dump, jobs=None):
    """Runs the three checks over the pairs; returns the findings, once each.

    A definition is an orphan only if no pair names it (the configurations
    of one module are checked together).
    """
    # Spawned workers: the pool's own threads make a fork unsafe.
    with concurrent.futures.ProcessPoolExecutor(
            max_workers=min(jobs or os.cpu_count(), len(pairs)),
            mp_context=multiprocessing.get_context("spawn")) as pool:
        results = list(pool.map(analyze_pair, [sany_dump] * len(pairs),
                                pairs))
    found = {}
    named, used, candidates = set(), set(), {}
    for result in results:
        for finding in result.findings:
            # The message names the configuration a constant lacks.
            found.setdefault((finding.check, finding.file, finding.line,
                              finding.name, finding.message), finding)
        named |= result.named
        used |= result.used
        candidates.update(result.candidates)
    for (module, name), (line, file) in sorted(candidates.items()):
        if (module, name) not in used and (module, name) not in named:
            found.setdefault(("properties", file, line, name), Finding(
                "properties", file, line, name,
                "%s is an invariant or temporal property no configuration "
                "checks and no definition a configuration "
                "reaches uses; fix: name it on an INVARIANT or PROPERTY "
                "line of a configuration, or delete the definition; see "
                "docs/rules/style/tla-conventions.md" % name))
    return list(found.values())
