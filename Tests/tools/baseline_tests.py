# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""tools/fit/baseline.py on made-up figures: no recordings and no fitting tool needed.

Every error in the made-up baseline is 1, every margin 0.05, so the expected outcome of each change follows from the
rules in docs/VALIDATION.md.

  python3 -I -B Tests/tools/baseline_tests.py
"""

import contextlib
import copy
import importlib.util
import io
import json
import pathlib
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("baseline", ROOT / "tools/fit/baseline.py")
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)

NAN, INF = float("nan"), float("inf")
ONSETS = "first 30 ms after onsets"
THIRD = "bass, attack 0.5, release 0: H3 size and phase"


def evaluation():
    return {"constants": {"a0": 0.001, "r0": 0.01}, "envelope_rms_db": 1.0, "envelope_rms_db_by_timing": [1.0] * 9,
            "envelope_rms_db_by_threshold": [1.0] * 4, "envelope_rms_db_by_ratio": [1.0] * 3, "onsets_db": 1.0,
            "steady_tones_db": 1.0, "slowest_release_seconds": 10.0}


def setting(attack, release):
    harmonics = {"percent": [1.0, 2.0], "phase_degrees": [10.0, 179.99999]}
    return {"attack_position": attack, "release_position": release,
            "h2_h3_percent": {"hardware": [1.0, 2.0], "model": [2.0, 3.0], "model_gain_held": [0.1, 0.1]},
            "h2_h3_phase_error_degrees": [-5.0, 20.0], "h2_h3_miss_percent": [1.0, 1.0], "gain_movement_db": 1.0,
            "onsets_db": 1.0, "recovery_rms_db": 1.0, "recovery_mean_db": -0.5,
            "by_frequency": [{"hz": hz, **{who: copy.deepcopy(harmonics) for who in
                                           ("hardware", "model", "model_gain_held")}}
                             for hz in (30, 40, 50, 60, 80, 100, 130)]}


def made_up():
    return {"reference": {"version": "0", "commit": "0"},
            "numerical_tolerance": {"other_figures": 1e-6, "phase_degrees": 1e-4},
            "judging": {"margins": {group: 0.05 for group in (
                            "envelope_total_db", "envelope_part_db", "onsets_db", "steady_tones_db",
                            "harmonic_percent", "recovery_db")},
                        "slowest_release_seconds": [5, 15], "not_covered": ["ctest"]},
            "figures": {"bass_training": {"settings": [setting(a, r) for a in (0, 0.5, 1) for r in (0, 0.5, 1)]},
                        "training": evaluation(), "test": evaluation()}}


class Case(unittest.TestCase):
    def setUp(self):
        self.baseline = made_up()
        self.figures = copy.deepcopy(self.baseline["figures"])
        self.training = {name: self.figures[name] for name in ("bass_training", "training")}
        self.settings = self.figures["bass_training"]["settings"]

    def judge(self, *targets, final=False):
        return tool.judge(self.baseline, self.figures if final else self.training, targets)

    def assertInvalid(self, *words, final=False):
        with self.assertRaises(tool.Invalid) as caught:
            self.judge(final=final)
        for word in words:
            self.assertIn(word, str(caught.exception))


class Outcomes(Case):
    def test_identical_is_unchanged(self):
        self.assertEqual(self.judge().outcome, "UNCHANGED")
        self.assertEqual(self.judge(ONSETS).outcome, "UNCHANGED")

    def test_changes_within_the_margin_are_unchanged(self):
        self.figures["training"]["onsets_db"] = 0.96
        self.figures["training"]["envelope_rms_db"] = 1.04
        self.assertEqual(self.judge(ONSETS).outcome, "UNCHANGED")

    def test_target_improved(self):
        self.figures["training"]["onsets_db"] = 0.8
        self.assertEqual(self.judge(ONSETS).outcome, "IMPROVED")

    def test_something_else_improved_is_not_the_target(self):
        self.figures["training"]["onsets_db"] = 0.8
        self.assertEqual(self.judge(THIRD).outcome, "UNCHANGED")

    def test_every_target_has_to_improve(self):
        self.figures["training"]["onsets_db"] = 0.8
        self.assertEqual(self.judge(ONSETS, THIRD).outcome, "UNCHANGED")

    def test_one_regression_outweighs_the_target(self):
        self.figures["training"]["onsets_db"] = 0.8
        self.settings[8]["recovery_rms_db"] = 1.2
        self.assertEqual(self.judge(ONSETS).outcome, "REGRESSED")

    def test_harmonic_that_overshoots_is_judged_by_its_distance(self):
        self.settings[3]["h2_h3_percent"]["model"][1] = 0.5  # was 1 above the hardware's 2, now 1.5 below
        self.assertEqual(self.judge().outcome, "REGRESSED")

    def test_slowest_release_outside_its_limits_is_a_regression(self):
        for seconds in (4.9, 15.1):
            self.figures["training"]["slowest_release_seconds"] = seconds
            self.assertEqual(self.judge().outcome, "REGRESSED")

    def test_what_a_topology_cannot_give_makes_it_incomplete(self):
        self.figures["training"].update(steady_tones_db=None, slowest_release_seconds=None, onsets_db=0.8)
        judgement = self.judge(ONSETS)
        self.assertEqual(judgement.outcome, "INCOMPLETE")
        # Still useful to explore with: what could be measured is judged.
        verdicts = {m.name: m.verdict for m in judgement.measurements}
        self.assertEqual(verdicts["training: " + ONSETS], "better")
        self.assertEqual(verdicts["compression curve, steady tones"], "missing")
        self.assertEqual(verdicts["slowest release"], "missing")

    def test_one_missing_harmonic_is_incomplete(self):
        self.settings[0]["h2_h3_miss_percent"][1] = None
        self.assertEqual(self.judge().outcome, "INCOMPLETE")

    def test_incomplete_even_with_a_regression_which_is_still_shown(self):
        self.figures["training"].update(steady_tones_db=None, onsets_db=1.5)
        judgement = self.judge()
        self.assertEqual(judgement.outcome, "INCOMPLETE")
        self.assertIn("worse", [m.verdict for m in judgement.measurements])

    def test_unknown_target(self):
        with self.assertRaisesRegex(ValueError, "no measurement"):
            self.judge("onset")


class Confirmation(Case):
    """Only the test recordings confirm anything, and only for a target they can show."""

    def test_training_alone_is_provisional(self):
        self.figures["training"]["onsets_db"] = 0.8
        self.assertFalse(self.judge(ONSETS).confirmed)

    def test_improved_on_both_parts(self):
        for part in ("training", "test"):
            self.figures[part]["onsets_db"] = 0.8
        judgement = self.judge(ONSETS, final=True)
        self.assertEqual((judgement.outcome, judgement.confirmed), ("IMPROVED", True))

    def test_improvement_that_does_not_hold_on_the_test_part(self):
        self.figures["training"]["onsets_db"] = 0.8
        judgement = self.judge(ONSETS, final=True)
        self.assertEqual((judgement.outcome, judgement.confirmed), ("UNCHANGED", False))

    def test_without_a_target_nothing_is_confirmed(self):
        for part in ("training", "test"):
            self.figures[part]["onsets_db"] = 0.8
        judgement = self.judge(final=True)
        self.assertEqual((judgement.outcome, judgement.confirmed), ("IMPROVED", False))

    def test_bass_harmonics_cannot_be_confirmed(self):
        self.settings[3]["h2_h3_miss_percent"][1] = 0.5
        judgement = self.judge(THIRD, final=True)
        self.assertEqual((judgement.outcome, judgement.confirmed), ("IMPROVED", False))
        self.assertIn("can't be confirmed", " ".join(judgement.notes))


class Validation(Case):
    def test_not_a_finite_number(self):
        for bad in (NAN, INF, -INF):
            with self.subTest(bad):
                self.setUp()
                self.figures["training"]["envelope_rms_db_by_timing"][4] = bad
                self.assertInvalid("training/envelope_rms_db_by_timing/4", "finite")

    def test_not_a_number_at_all(self):
        for bad in ("1.0", True, [1.0]):
            with self.subTest(bad):
                self.setUp()
                self.figures["training"]["onsets_db"] = bad
                self.assertInvalid("training/onsets_db", "number")

    def test_negative_error(self):
        self.figures["training"]["onsets_db"] = -1.0
        self.assertInvalid("training/onsets_db", "negative")

    def test_missing_and_unknown_names(self):
        self.figures["training"]["onset_db"] = self.figures["training"].pop("onsets_db")
        self.assertInvalid("training/onsets_db is missing", "training/onset_db is unknown")

    def test_missing_run(self):
        del self.training["bass_training"]
        self.assertInvalid("bass_training is missing")

    def test_array_of_another_length(self):
        self.figures["training"]["envelope_rms_db_by_ratio"].append(1.0)
        self.assertInvalid("training/envelope_rms_db_by_ratio", "3", "4")

    def test_list_where_an_object_belongs(self):
        self.training["training"] = []
        self.assertInvalid("training should be an object")

    def test_missing_bass_setting(self):
        del self.settings[4]
        self.assertInvalid("attack 0.5, release 0.5 is missing")

    def test_duplicated_bass_setting(self):
        self.settings[8] = copy.deepcopy(self.settings[7])
        self.assertInvalid("attack 1, release 0.5 is there 2 times", "attack 1, release 1 is missing")

    def test_bass_settings_in_another_order(self):
        self.settings.reverse()
        self.assertInvalid("order")

    def test_other_frequencies(self):
        self.settings[0]["by_frequency"][2]["hz"] = 55
        self.assertInvalid("bass_training/settings/0/by_frequency", "55")

    def test_other_recordings_or_another_analysis(self):
        # The hardware's own harmonics don't depend on the candidate.
        self.settings[0]["h2_h3_percent"]["hardware"][0] = 1.1
        self.assertInvalid("hardware", "other recordings")

    def test_phase_outside_the_circle(self):
        self.settings[0]["h2_h3_phase_error_degrees"][0] = 181.0
        self.assertInvalid("h2_h3_phase_error_degrees/0", "180")

    def test_parts_measured_with_different_constants(self):
        self.figures["test"]["constants"]["r0"] = 0.02
        self.assertInvalid("constants", final=True)

    def test_a_broken_baseline_is_not_compared_with(self):
        self.baseline["figures"]["training"]["onsets_db"] = None
        self.assertInvalid("baseline", "training/onsets_db")

    def test_broken_margins(self):
        for bad in (NAN, -0.1, None):
            with self.subTest(bad):
                self.setUp()
                self.baseline["judging"]["margins"]["onsets_db"] = bad
                self.assertInvalid("margins/onsets_db")


class Check(Case):
    def check(self):
        with contextlib.redirect_stdout(io.StringIO()):
            return tool.check(self.baseline, self.figures)

    def test_the_same_figures(self):
        self.assertEqual(self.check(), 0)

    def test_tolerance(self):
        self.figures["test"]["onsets_db"] = 1.0 + 0.9e-6
        self.assertEqual(self.check(), 0)
        self.figures["test"]["onsets_db"] = 1.0 + 1.1e-6
        self.assertEqual(self.check(), 1)

    def test_phase_goes_round(self):
        # 179.99999 and -179.99999 are 0.00002 degrees apart.
        self.settings[0]["by_frequency"][0]["model"]["phase_degrees"][1] = -179.99999
        self.assertEqual(self.check(), 0)
        self.settings[0]["by_frequency"][0]["model"]["phase_degrees"][1] = -179.9
        self.assertEqual(self.check(), 1)

    def test_phase_difference(self):
        for a, b, apart in ((180, -180, 0), (179, -179, 2), (-90, 90, 180), (10, 30, 20), (0, 540, 180), (0, 720, 0)):
            self.assertAlmostEqual(tool.degrees_apart(a, b), apart)
            self.assertAlmostEqual(tool.degrees_apart(b, a), apart)

    def test_nan_is_never_the_same(self):
        self.figures["test"]["onsets_db"] = NAN
        with self.assertRaises(tool.Invalid):
            self.check()

    def test_unmeasured_is_never_the_same(self):
        self.figures["test"]["onsets_db"] = None
        self.assertEqual(self.check(), 1)


class CommandLine(Case):
    """Exit codes, and which recordings are used for what."""

    def run_main(self, *arguments):
        self.runs = []

        def measure(program, data, names, options=()):
            self.runs += names
            return {name: self.figures[name] for name in names}

        out = io.StringIO()
        with mock.patch.object(tool, "measure", measure), mock.patch.object(tool, "load", lambda: self.baseline), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            try:
                code = tool.main(list(arguments))
            except SystemExit as stop:
                code = stop.code
        self.output = out.getvalue()
        return code

    def test_codes(self):
        self.assertEqual(self.run_main("compare"), tool.EXIT["UNCHANGED"])
        self.figures["training"]["onsets_db"] = 0.8
        self.assertEqual(self.run_main("compare", "--target", ONSETS), tool.EXIT["IMPROVED"])
        self.assertIn("PROVISIONAL", self.output)
        self.figures["training"]["onsets_db"] = 1.2
        self.assertEqual(self.run_main("compare"), tool.EXIT["REGRESSED"])
        self.figures["training"]["onsets_db"] = None
        self.assertEqual(self.run_main("compare"), tool.EXIT["INCOMPLETE"])
        self.figures["training"]["onsets_db"] = NAN
        self.assertEqual(self.run_main("compare"), tool.EXIT["INVALID"])
        self.assertIn("INVALID", self.output)
        codes = [*tool.EXIT.values(), 2]  # 2: wrong usage, from argparse
        self.assertEqual(len(set(codes)), len(codes))

    def test_zero_only_for_a_confirmed_improvement(self):
        self.assertNotIn(0, tool.EXIT.values())
        for part in ("training", "test"):
            self.figures[part]["onsets_db"] = 0.8
        self.assertEqual(self.run_main("compare", "--final", "--target", ONSETS), 0)
        self.assertIn("test", self.runs)

    def test_training_comparison_leaves_the_test_part_alone(self):
        self.run_main("compare", "--target", ONSETS)
        self.assertNotIn("test", self.runs)

    def test_final_needs_a_target(self):
        self.assertEqual(self.run_main("compare", "--final"), 2)
        self.assertEqual(self.runs, [])

    def test_final_spares_the_test_part_when_training_fails(self):
        for onsets in (1.0, 1.2, None):
            self.figures["training"]["onsets_db"] = onsets
            self.assertNotEqual(self.run_main("compare", "--final", "--target", ONSETS), 0)
            self.assertNotIn("test", self.runs)

    def test_final_spares_the_test_part_for_a_target_it_cannot_show(self):
        self.settings[3]["h2_h3_miss_percent"][1] = 0.5
        self.assertEqual(self.run_main("compare", "--final", "--target", THIRD), tool.EXIT["IMPROVED"])
        self.assertNotIn("test", self.runs)

    def test_unknown_target_measures_nothing(self):
        self.assertEqual(self.run_main("compare", "--target", "onset"), 2)
        self.assertEqual(self.runs, [])

    def test_write_refuses_incomplete_and_invalid_figures(self):
        for bad in (None, NAN):
            self.figures["training"]["onsets_db"] = bad
            with mock.patch.object(tool, "FILE") as file:
                self.assertEqual(self.run_main("write", "1", "abc"), tool.EXIT["INVALID"])
                file.write_text.assert_not_called()


class Reading(unittest.TestCase):
    def test_what_the_tool_writes_for_nan(self):
        # C++ prints nan and inf, which aren't JSON; Python's own spelling is NaN and Infinity.
        for word in ("nan", "-inf", "NaN", "-Infinity"):
            with self.assertRaisesRegex(tool.Invalid, "onsets_db"):
                tool.parse('{"envelope_rms_db": 1.0, "onsets_db": ' + word + "}", "training")

    def test_cut_short(self):
        with self.assertRaisesRegex(tool.Invalid, "training"):
            tool.parse('{"envelope_rms_db": 1.0', "training")

    def test_the_same_name_twice(self):
        with self.assertRaisesRegex(tool.Invalid, "onsets_db"):
            tool.parse('{"onsets_db": 1.0, "onsets_db": 2.0}', "training")


class Shipped(unittest.TestCase):
    def test_the_shipped_baseline_is_valid(self):
        baseline = tool.load()
        tool.validate_baseline(baseline)
        self.assertEqual(tool.judge(baseline, baseline["figures"]).outcome, "UNCHANGED")


if __name__ == "__main__":
    unittest.main()
