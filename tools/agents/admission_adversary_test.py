# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""admission's concurrency gate under attack (plan step F798): a pool whose
limit is of the wrong type must not admit, and must not crash (a crash is
not a refusal: gate_adversary.py)."""

import unittest

import admission
import gate_adversary


class ConcurrencyLimitTest(unittest.TestCase):

    RUNNING = ["agy"]

    def test_a_limit_of_the_wrong_type_does_not_admit(self):
        box = {"limit": 2}

        def gate():
            pool = {"name": "P", "concurrency": box["limit"],
                    "providers": ["agy"]}
            return admission.concurrency_refusal(pool, self.RUNNING) is None

        mutations = [(name, lambda v=value: box.update(limit=v))
                     for name, value in gate_adversary.edge_values()]
        gate_adversary.assert_fails_closed(
            self, gate, lambda: box.update(limit=2), mutations,
            # None is the explicit "no limit"; 2**63 and inf are limits no
            # job count reaches: only nan has no order, and must refuse.
            recognised=("None", "2**63", "inf"))


if __name__ == "__main__":
    unittest.main()
