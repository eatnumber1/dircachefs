# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the TLA+ spec checks (plan step 12.27a).

Each check of spec_check.py (constants, frame, properties) runs over
committed fixtures in testdata/: the known-bad ones, one per failure the
check must catch, each of which must produce exactly the findings listed here
(check, file, line, name), and the known-good ones, which must produce none.
A construct the checker cannot read must be a finding that names it, so the
fixtures include one for each reader: SANY, TLC's configuration reader and
the frame analysis.
"""

import os
import sys
import unittest

import spec_check

# sany_dump, testdata: filled from the command line
ARGS = {}


def pair(directory, spec, config=None, srcs=()):
    root = os.path.join(ARGS["testdata"], directory)
    return spec_check.Pair(
        spec=os.path.join(root, spec + ".tla"),
        config=os.path.join(root, (config or spec) + ".cfg"),
        srcs=tuple(os.path.join(root, src + ".tla") for src in srcs))


def run_check(*pairs):
    return spec_check.check(list(pairs), ARGS["sany_dump"])


def findings(*pairs):
    return {(f.check, os.path.basename(f.file), f.line, f.name)
            for f in run_check(*pairs)}


class AcceptsGoodModulesTest(unittest.TestCase):

    def test_complete_module_has_no_findings(self):
        self.assertEqual(
            run_check(pair("good", "Good", srcs=["GoodBase", "GoodInner"])),
            [])

    def test_invariants_split_across_two_configs_are_not_orphans(self):
        self.assertEqual(
            run_check(pair("good", "Union", "UnionLeft"),
                      pair("good", "Union", "UnionRight")), [])

    def test_an_invariant_one_config_leaves_out_is_an_orphan_alone(self):
        self.assertEqual(
            findings(pair("good", "Union", "UnionLeft")),
            {("properties", "Union.tla", 8, "Right")})

    def test_step_a_config_replaces_by_false_needs_no_frame(self):
        self.assertEqual(run_check(pair("good", "FrameFalse")), [])

    def test_record_argument_with_a_prime_is_a_value_and_a_tuple_a_helper(self):
        self.assertEqual(run_check(pair("good", "RecordArgument")), [])


def messages(p, name):
    """The messages of the findings of `p` that name `name`."""
    return [f.message for f in run_check(p) if f.name == name]


class RefusalTextTest(unittest.TestCase):
    """Each refusal's whole text, fix clause included: an author acts on it."""

    def test_constant_no_value_says_the_whole_fix(self):
        p = pair("bad", "ConstantsUnassigned")
        self.assertEqual(messages(p, "B"), [
            "constant B is assigned by neither `=` nor `<-` in %s; fix: "
            "assign it a value in that configuration, or remove the constant "
            "from the spec; see docs/rules/style/tla-conventions.md"
            % p.config])

    def test_config_name_no_module_declares_says_the_whole_fix(self):
        p = pair("bad", "Dangling")
        self.assertEqual(messages(p, "Ghost"), [
            "%s names Ghost, which no module declares as a constant; fix: "
            "declare or define it in the spec's modules, or remove the name "
            "from the configuration; see docs/rules/style/tla-conventions.md"
            % p.config])

    def test_config_entry_the_checks_do_not_read_says_the_whole_fix(self):
        p = pair("bad", "ModuleConstant")
        self.assertEqual(messages(p, "Inner"), [
            "%s uses Inner (module_constant), which the checks do not read; "
            "fix: remove "
            "that entry from the configuration; see "
            "docs/rules/style/tla-conventions.md" % p.config])

    def test_action_that_leaves_a_variable_out_says_the_whole_fix(self):
        p = pair("bad", "FrameMissing")
        self.assertEqual(messages(p, "y"), [
            "action Bad does not prime y or list it in UNCHANGED; fix: prime "
            "it in that action, or list it in its UNCHANGED"])

    def test_orphan_property_says_the_whole_fix(self):
        p = pair("bad", "Orphans")
        self.assertEqual(messages(p, "Unchecked"), [
            "Unchecked is an invariant or temporal property no configuration "
            "checks and no definition a configuration reaches uses; fix: "
            "name it on an INVARIANT or PROPERTY line of a configuration, or "
            "delete the definition; see docs/rules/style/tla-conventions.md"])


class ConstantsCheckTest(unittest.TestCase):

    def test_constant_no_config_value_names_is_found(self):
        self.assertEqual(
            findings(pair("bad", "ConstantsUnassigned")),
            {("constants", "ConstantsUnassigned.tla", 2, "B")})

    def test_constant_of_an_extended_module_is_found(self):
        # Configurations once lacked LongNames, which dcfs.tla
        # declares and MC.tla extends (CI run 39138000104).
        self.assertEqual(
            findings(pair("bad", "ConstantsExtended",
                          srcs=["ConstantsBase"])),
            {("constants", "ConstantsBase.tla", 2, "LongNames")})

    def test_constant_an_instance_takes_from_its_module_is_found(self):
        self.assertEqual(
            findings(pair("bad", "ConstantsInstance",
                          srcs=["ConstantsInner"])),
            {("constants", "ConstantsInstance.tla", 3, "K")})

    def test_finding_names_the_file_line_check_and_constant(self):
        [finding] = run_check(pair("bad", "ConstantsUnassigned"))
        self.assertRegex(
            str(finding),
            r"ConstantsUnassigned\.tla:2: \[constants\] .*\bB\b.*"
            r"ConstantsUnassigned\.cfg")


class FrameCheckTest(unittest.TestCase):

    def test_action_that_leaves_a_variable_out_is_found(self):
        self.assertEqual(findings(pair("bad", "FrameMissing")),
                         {("frame", "FrameMissing.tla", 6, "y")})

    def test_branch_that_leaves_a_variable_out_is_found_at_the_branch(self):
        self.assertEqual(findings(pair("bad", "FrameBranch")),
                         {("frame", "FrameBranch.tla", 8, "y")})

    def test_variable_neither_an_action_nor_its_helper_covers_is_found(self):
        self.assertEqual(findings(pair("bad", "FrameHelper")),
                         {("frame", "FrameHelper.tla", 6, "z")})

    def test_the_step_a_config_replaces_an_action_with_is_what_is_checked(self):
        self.assertEqual(findings(pair("bad", "FrameReplaced")),
                         {("frame", "FrameReplaced.tla", 6, "y")})

    def test_recursive_action_is_a_finding_naming_it(self):
        self.assertEqual(findings(pair("bad", "FrameRecursive")),
                         {("frame", "FrameRecursive.tla", 6, "Loop")})


class FalseOutsideAnActionTest(unittest.TestCase):
    """FALSE is a step never taken only where a step stands."""

    def test_false_a_variable_takes_as_its_value_is_checked(self):
        self.assertEqual(findings(pair("bad", "FalseValue")),
                         {("frame", "FalseValue.tla", 6, "y")})

    def test_false_in_a_set_a_variable_ranges_over_is_checked(self):
        self.assertEqual(findings(pair("bad", "FalseSet")),
                         {("frame", "FalseSet.tla", 5, "y")})

    def test_false_conjoined_inside_a_value_is_checked(self):
        self.assertEqual(findings(pair("bad", "FalseConjunct")),
                         {("frame", "FalseConjunct.tla", 7, "y")})


class ReplacementsAreAppliedTest(unittest.TestCase):

    def test_the_next_a_config_replaces_is_what_is_checked(self):
        self.assertEqual(findings(pair("bad", "ReplacedNext")),
                         {("frame", "ReplacedNext.tla", 7, "y")})

    def test_unchanged_operand_a_config_replaces_is_what_is_read(self):
        self.assertEqual(findings(pair("bad", "ReplacedUnchanged")),
                         {("frame", "ReplacedUnchanged.tla", 8, "y")})

    def test_temporal_definition_a_config_replaces_is_what_is_read(self):
        self.assertEqual(findings(pair("bad", "ReplacedTemporal")),
                         {("frame", "ReplacedTemporal.tla", 8, "y")})


class PropertiesCheckTest(unittest.TestCase):

    def test_invariant_and_temporal_property_no_config_checks_are_found(self):
        self.assertEqual(
            findings(pair("bad", "Orphans")),
            {("properties", "Orphans.tla", 6, "Unchecked"),
             ("properties", "Orphans.tla", 7, "Eventually")})

    def test_names_a_config_references_that_do_not_exist_are_found(self):
        self.assertEqual(
            findings(pair("bad", "Dangling")),
            {("properties", "Dangling.cfg", 3, "Ghost"),
             ("properties", "Dangling.cfg", 4, "NoSuchDef"),
             ("properties", "Dangling.cfg", 5, "NoSuchInv"),
             ("properties", "Dangling.cfg", 6, "NoSuchProp"),
             ("properties", "Dangling.cfg", 7, "Takes")})

    def test_property_only_a_dead_definition_uses_is_an_orphan(self):
        self.assertEqual(findings(pair("bad", "HiddenOrphan")),
                         {("properties", "HiddenOrphan.tla", 7, "Hidden")})

    def test_the_inv_of_an_instantiated_module_is_not_the_one_checked(self):
        self.assertEqual(
            findings(pair("bad", "SameName", srcs=["SameNameInner"])),
            {("properties", "SameNameInner.tla", 3, "Inv")})


class FailsClosedTest(unittest.TestCase):

    def test_module_sany_cannot_parse_is_a_finding(self):
        self.assertEqual(findings(pair("bad", "Broken")),
                         {("read", "Broken.tla", 4, "Broken.tla")})

    def test_config_tlc_cannot_read_is_a_finding(self):
        self.assertEqual(findings(pair("bad", "Aliased")),
                         {("read", "Aliased.cfg", 2, "Aliased.cfg")})

    def test_action_passed_as_an_argument_is_a_finding_naming_it(self):
        self.assertEqual(findings(pair("bad", "ArgAction")),
                         {("frame", "ArgAction.tla", 5, "A")})

    def test_action_forwarded_through_two_operators_is_the_same_finding(self):
        self.assertEqual(findings(pair("bad", "ArgForwarded")),
                         {("frame", "ArgForwarded.tla", 6, "B")})

    def test_construct_the_analysis_does_not_model_is_a_finding(self):
        self.assertEqual(findings(pair("bad", "Labelled")),
                         {("frame", "Labelled.tla", 5, "LabelNode")})

    def test_operator_parameter_applied_is_a_finding_naming_it(self):
        self.assertEqual(findings(pair("bad", "ParamApplied")),
                         {("frame", "ParamApplied.tla", 6, "F")})

    def test_specification_without_a_next_state_relation_is_a_finding(self):
        self.assertEqual(findings(pair("bad", "NoSquare")),
                         {("frame", "NoSquare.tla", 5, "Spec")})

    def test_per_module_assignment_is_a_finding_naming_it(self):
        self.assertEqual(findings(pair("bad", "ModuleConstant")),
                         {("read", "ModuleConstant.cfg", 4, "Inner")})

    def test_per_module_override_is_a_finding_naming_it(self):
        self.assertEqual(findings(pair("bad", "ModuleOverride")),
                         {("read", "ModuleOverride.cfg", 3, "Inner")})


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("sany_dump", "testdata"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
