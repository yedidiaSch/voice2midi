"""QA checks of the accuracy gate in tools/v2m_eval.py on degenerate runs."""
import copy
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import v2m_eval  # noqa: E402

BASE = {"kind": "run", "split": "tune", "rows": [{"id": "a"}], "summary": {"sets": {"s": {
    "notes": {"f_onset_pitch": 0.5},
    "fidelity": {"cents_median": 10.0, "cents_p90": 40.0, "coverage": 0.9, "dyn_corr": 0.8, "vel_corr": 0.6}}}}}


class GateDegenerate(unittest.TestCase):
    def bad_after(self, group, key, value):
        new = copy.deepcopy(BASE)
        new["summary"]["sets"]["s"][group][key] = value
        return v2m_eval.gate_check(BASE, new)[1]

    def test_identical_passes(self):
        self.assertEqual(v2m_eval.gate_check(BASE, copy.deepcopy(BASE))[1], [])

    def test_none_and_nan_fail(self):
        for group, rules in (("notes", ["f_onset_pitch"]), ("fidelity", BASE["summary"]["sets"]["s"]["fidelity"])):
            for key in rules:
                for value in (None, math.nan):
                    self.assertEqual(len(self.bad_after(group, key, value)), 1, (key, value))

    def test_flattened_dynamics_fail(self):
        self.assertTrue(self.bad_after("fidelity", "dyn_corr", 0.0))
        self.assertTrue(self.bad_after("fidelity", "vel_corr", 0.0))

    def test_silent_engine_has_no_dynamics_score(self):
        self.assertEqual(v2m_eval.dynamics_fidelity([-20.0] * 50, []), {"dyn_corr": None, "vel_corr": None})


if __name__ == "__main__":
    unittest.main()
