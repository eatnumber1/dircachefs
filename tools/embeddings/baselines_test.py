# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for baselines.py (step 25.27-exp)."""

import unittest

import numpy as np

import baselines


class TokenizeTest(unittest.TestCase):
    def test_renamed_copy_normalizes_alike(self):
        a = baselines.normalize(baselines.tokenize("int x = Foo(3, \"a\");"))
        b = baselines.normalize(baselines.tokenize("int yy = Bar(9, \"b\");"))
        self.assertEqual(a, b)
        self.assertEqual(a[:3], ["int", "ID", "="])

    def test_keywords_survive_normalization(self):
        tokens = baselines.normalize(baselines.tokenize("return nullptr;"))
        self.assertEqual(tokens, ["return", "nullptr", ";"])

    def test_call_names_skip_keywords(self):
        tokens = baselines.tokenize("if (a) { Foo(b); sizeof(c); x::Bar(); }")
        self.assertEqual(baselines.call_names(tokens), ["Foo", "x::Bar"])


class WinnowTest(unittest.TestCase):
    def test_shared_run_shares_a_fingerprint(self):
        run = list("abcdefghij")
        left = baselines.winnow(["x", "y"] + run + ["z"])
        right = baselines.winnow(["q"] + run + ["r", "s", "t"])
        self.assertTrue(left & right)

    def test_unrelated_sequences_share_nothing(self):
        self.assertFalse(baselines.winnow(list("abcdefghij")) &
                         baselines.winnow(list("klmnopqrst")))

    def test_short_sequence_has_no_fingerprints(self):
        self.assertEqual(baselines.winnow(["a", "b"]), set())


class MatrixTest(unittest.TestCase):
    def test_jaccard(self):
        m = baselines.jaccard_matrix([{1, 2, 3}, {2, 3, 4}, {9}])
        self.assertAlmostEqual(m[0, 1], 0.5)
        self.assertAlmostEqual(m[0, 0], 1.0)
        self.assertEqual(m[0, 2], 0.0)

    def test_multiset_jaccard_counts_repeats(self):
        a = ["f", "f", "g"]
        b = ["f", "g", "g"]
        m = baselines.multiset_jaccard_matrix([a, b, a], min_total=3)
        self.assertAlmostEqual(m[0, 1], 2 / 4)
        self.assertAlmostEqual(m[0, 2], 1.0)

    def test_multiset_jaccard_ignores_tiny_lists(self):
        m = baselines.multiset_jaccard_matrix([["f"], ["f"]], min_total=3)
        self.assertEqual(m[0, 1], 0.0)

    def test_ties_order_by_size_then_index(self):
        scores = np.array([[1, 1, 1], [1, 1, 1], [1, 1, 1]], dtype=float)
        size = np.array([[0, 5, 9], [5, 0, 7], [9, 7, 0]], dtype=float)
        top = baselines.top_pairs(scores, 3, size)
        self.assertEqual([(i, j) for i, j, _ in top], [(0, 2), (1, 2), (0, 1)])
        ranks = baselines.pair_ranks(scores, [(0, 1), (0, 2)], size)
        self.assertEqual(ranks, {(0, 1): 3, (0, 2): 1})


class TextTest(unittest.TestCase):
    def test_words_split_identifiers(self):
        self.assertEqual(baselines.words("ReadDirNames read_dir 2x"),
                         ["read", "dir", "names", "read", "dir", "2"])

    def test_bm25_prefers_the_matching_document(self):
        bm25 = baselines.Bm25([["a", "b"], ["c", "d"], ["a", "a", "e"]])
        scores = bm25.scores(["a"])
        self.assertGreater(scores[0], scores[1])
        self.assertGreater(scores[2], scores[1])
        self.assertEqual(scores[1], 0.0)

    def test_idf_cosine_weighs_rare_grams(self):
        docs = [{"the", "cat"}, {"the", "dog"}, {"the", "emu"}]
        m = baselines.idf_cosine_matrix(docs, docs + [set()])
        self.assertAlmostEqual(m[0, 0], 1.0, places=5)
        self.assertLess(m[0, 1], 0.5)
        self.assertEqual(m[0, 3], 0.0)

    def test_char_and_word_grams(self):
        self.assertEqual(baselines.word_grams("Read the file"),
                         {"read", "the", "file", "read the", "the file"})
        self.assertIn(" rea", baselines.char_grams("read"))


if __name__ == "__main__":
    unittest.main()
