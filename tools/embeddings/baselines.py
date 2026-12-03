# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The deterministic baselines of the embeddings benchmark (step 25.27-exp).

Use 0: normalized-token winnowing and call-multiset Jaccard. Use a: BM25
and file-glob/token triggers. Use c: IDF-weighted word and character n-gram
overlap. The parameters are fixed here, before any result was seen, and
none was tuned on the ground truth.
"""

import collections
import math
import re
import zlib

import numpy as np

KEYWORDS = frozenset("""alignas alignof and auto bool break case catch char
class co_await co_return co_yield const consteval constexpr constinit
const_cast continue decltype default delete do double dynamic_cast else enum
explicit extern false float for friend goto if inline int long mutable
namespace new noexcept not nullptr operator or private protected public
register reinterpret_cast return short signed sizeof static static_assert
static_cast struct switch template this thread_local throw true try typedef
typeid typename union unsigned using virtual void volatile while""".split())

_TOKEN = re.compile(
    r"\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'|[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*"
    r"|\d[\w.']*|->|::|<<=|>>=|[-+*/%&|^<>=!]=|&&|\|\||<<|>>|\+\+|--|\S",
    re.S)

# Winnowing (Schleimer, Wilkerson and Aiken, SIGMOD 2003): k-gram length
# and window size. Any shared run of at least k + w - 1 = 8 tokens is
# guaranteed to share a fingerprint.
WINNOW_K = 5
WINNOW_WINDOW = 4

# A function with fewer calls has a call multiset too small to compare:
# two one-call functions calling the same function would score 1.0.
MIN_CALLS = 3


def tokenize(code):
    """Returns the C++ tokens of `code`."""
    return _TOKEN.findall(code)


def normalize(tokens):
    """Replaces identifiers, numbers and literals by their class, so a
    renamed copy (a Type-2 clone) has the same sequence."""
    out = []
    for token in tokens:
        if token[0] == '"':
            out.append("STR")
        elif token[0] == "'":
            out.append("CH")
        elif token[0].isdigit():
            out.append("NUM")
        elif re.match(r"[A-Za-z_]", token):
            out.append(token if token in KEYWORDS else "ID")
        else:
            out.append(token)
    return out


def call_names(tokens):
    """Returns the names called (an identifier followed by '(')."""
    return [a for a, b in zip(tokens, tokens[1:])
            if b == "(" and re.match(r"[A-Za-z_]", a) and a not in KEYWORDS]


def winnow(tokens, k=WINNOW_K, window=WINNOW_WINDOW):
    """Returns the set of winnowing fingerprints of a token sequence."""
    hashes = [zlib.crc32(" ".join(tokens[i:i + k]).encode())
              for i in range(len(tokens) - k + 1)]
    chosen = set()
    for start in range(max(len(hashes) - window + 1, 1)):
        part = hashes[start:start + window]
        if part:
            # The rightmost minimum, as in the paper.
            best = len(part) - 1 - part[::-1].index(min(part))
            chosen.add((start + best, part[best]))
    return {h for _, h in chosen}


def jaccard_matrix(sets):
    """Returns the N x N Jaccard similarity of N sets of hashables."""
    column = {}
    for s in sets:
        for item in s:
            column.setdefault(item, len(column))
    matrix = np.zeros((len(sets), len(column)), dtype=np.float32)
    for row, s in enumerate(sets):
        for item in s:
            matrix[row, column[item]] = 1
    inter = matrix @ matrix.T
    size = matrix.sum(1)
    union = size[:, None] + size[None, :] - inter
    return np.divide(inter, union, out=np.zeros_like(inter), where=union > 0)


def multiset_jaccard_matrix(multisets, min_total=MIN_CALLS):
    """Returns the N x N multiset Jaccard (sum of minima over sum of
    maxima) of N lists of names; 0 for a list with fewer than `min_total`.
    """
    counters = [collections.Counter(m) for m in multisets]
    column = {}
    for c in counters:
        for name in c:
            column.setdefault(name, len(column))
    counts = np.zeros((len(counters), len(column)), dtype=np.float32)
    for row, c in enumerate(counters):
        for name, n in c.items():
            counts[row, column[name]] = n
    # sum_v min(a_v, b_v) = sum over t >= 1 of #{v : a_v >= t and b_v >= t}.
    inter = np.zeros((len(counters), len(counters)), dtype=np.float32)
    for level in range(1, int(counts.max()) + 1):
        at_least = (counts >= level).astype(np.float32)
        inter += at_least @ at_least.T
    total = counts.sum(1)
    union = total[:, None] + total[None, :] - inter
    result = np.divide(inter, union, out=np.zeros_like(inter), where=union > 0)
    small = total < min_total
    result[small, :] = 0
    result[:, small] = 0
    return result


def top_pairs(matrix, count, size=None):
    """Returns the `count` best (i, j, score) with i < j, best first.

    Equal scores (winnowing gives 1.0 to every renamed copy) are ordered by
    `size`, an N x N matrix of the pair's size, biggest first: a 200-token
    copy outranks a 12-token one, as a clone report would list them. Then by
    index.
    """
    rows, cols = np.triu_indices(matrix.shape[0], k=1)
    scores = matrix[rows, cols]
    sizes = np.zeros_like(scores) if size is None else size[rows, cols]
    order = np.lexsort((np.arange(len(scores)), -sizes, -scores))[:count]
    return [(int(rows[o]), int(cols[o]), float(scores[o])) for o in order]


def pair_ranks(matrix, pairs, size=None):
    """Returns {pair: 1-based rank among all i < j pairs} for `pairs`, by
    the order top_pairs lists them in (ties on both score and size share a
    rank, so a method that scores everything alike is not credited)."""
    rows, cols = np.triu_indices(matrix.shape[0], k=1)
    scores = matrix[rows, cols]
    sizes = np.zeros_like(scores) if size is None else size[rows, cols]
    ranks = {}
    for i, j in pairs:
        better = (scores > matrix[i, j]) | (
            (scores == matrix[i, j]) &
            (sizes > (0 if size is None else size[i, j])))
        ranks[(i, j)] = int(better.sum()) + 1
    return ranks


_WORD = re.compile(r"[A-Za-z][a-z]+|[A-Z]+(?![a-z])|\d+")


def words(text):
    """Returns the lower-cased words of `text`, identifiers split at case
    changes and underscores (`ReadDirNames` -> read, dir, names)."""
    return [w.lower() for w in _WORD.findall(text)]


class Bm25:
    """Okapi BM25 over a list of token lists (Robertson and Zaragoza, 2009;
    k1 = 1.2, b = 0.75 are the values Lucene and Elasticsearch default to)."""

    K1 = 1.2
    B = 0.75

    def __init__(self, documents):
        self.counts = [collections.Counter(d) for d in documents]
        self.lengths = [len(d) for d in documents]
        self.average = sum(self.lengths) / max(len(documents), 1)
        frequency = collections.Counter()
        for c in self.counts:
            frequency.update(c.keys())
        n = len(documents)
        self.idf = {t: math.log(1 + (n - f + 0.5) / (f + 0.5))
                    for t, f in frequency.items()}

    def scores(self, query):
        """Returns one score per document for the token list `query`."""
        out = np.zeros(len(self.counts))
        terms = collections.Counter(t for t in query if t in self.idf)
        for index, counts in enumerate(self.counts):
            norm = self.K1 * (1 - self.B + self.B * self.lengths[index]
                              / self.average)
            for term in terms:
                f = counts.get(term, 0)
                if f:
                    out[index] += self.idf[term] * f * (self.K1 + 1) / (
                        f + norm)
        return out


def word_grams(text):
    """Word unigrams and bigrams of `text`."""
    w = words(text)
    return set(w) | {a + " " + b for a, b in zip(w, w[1:])}


def char_grams(text, n=4):
    """Character n-grams within the words of `text`, each word padded with
    spaces so word edges count."""
    grams = set()
    for w in words(text):
        padded = " " + w + " "
        grams.update(padded[i:i + n] for i in range(len(padded) - n + 1))
    return grams


def idf_cosine_matrix(sets_a, sets_b):
    """Returns the |A| x |B| cosine of IDF-weighted binary n-gram vectors.

    The IDF of a gram is log(1 + N / df) over all the sets given (both
    sides), so a gram every unit shares counts for little.
    """
    frequency = collections.Counter()
    for grams in list(sets_a) + list(sets_b):
        frequency.update(grams)
    total = len(sets_a) + len(sets_b)
    column = {g: i for i, g in enumerate(frequency)}
    weight = np.zeros(len(column), dtype=np.float32)
    for g, i in column.items():
        weight[i] = math.log(1 + total / frequency[g]) ** 2

    def binary(sets):
        m = np.zeros((len(sets), len(column)), dtype=np.float32)
        for row, grams in enumerate(sets):
            for g in grams:
                m[row, column[g]] = 1
        return m

    a, b = binary(sets_a), binary(sets_b)
    norm_a = np.sqrt((a * weight).sum(1))
    norm_b = np.sqrt((b * weight).sum(1))
    shared = (a * weight) @ b.T
    scale = norm_a[:, None] * norm_b[None, :]
    return np.divide(shared, scale, out=np.zeros_like(shared),
                     where=scale > 0)
