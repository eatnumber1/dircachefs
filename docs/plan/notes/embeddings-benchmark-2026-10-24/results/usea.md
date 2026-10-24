## Use a: rule retrieval per hunk

| quantity | value |
|---|---|
| rows of review-findings.tsv | 871 |
| usable rows (file:line, a rule that resolves, code recoverable) | 301 |
| ... rule cell names a rule file ('named') | 84 |
| ... rule cell names a docs/style.md section only ('section') | 217 |
| rule files in the corpus | 505 |

### Recall, corpus: all rule files (505 rules)

| method | recall@10 | named rows | section rows | recall@30 | named rows | section rows |
|---|---|---|---|---|---|---|
| BM25 only | 118/301 (39.2%) | 27.4% | 43.8% | 192/301 (63.8%) | 39.3% | 73.3% |
| file glob + tokens | 128/301 (42.5%) | 25.0% | 49.3% | 189/301 (62.8%) | 38.1% | 72.4% |
| baseline | 129/301 (42.9%) | 27.4% | 48.8% | 204/301 (67.8%) | 44.0% | 77.0% |
| granite-embedding-30m-english | 147/301 (48.8%) | 22.6% | 59.0% | 205/301 (68.1%) | 44.0% | 77.4% |
| granite-embedding-30m-english + baseline | 144/301 (47.8%) | 28.6% | 55.3% | 218/301 (72.4%) | 45.2% | 82.9% |
| unixcoder-base | 114/301 (37.9%) | 22.6% | 43.8% | 193/301 (64.1%) | 40.5% | 73.3% |
| unixcoder-base + baseline | 115/301 (38.2%) | 29.8% | 41.5% | 211/301 (70.1%) | 44.0% | 80.2% |
| bge-small-en-v1.5 | 138/301 (45.8%) | 27.4% | 53.0% | 205/301 (68.1%) | 44.0% | 77.4% |
| bge-small-en-v1.5 + baseline | 128/301 (42.5%) | 31.0% | 47.0% | 226/301 (75.1%) | 46.4% | 86.2% |
| random ranking | 15.0% |  |  | 35.1% |  |  |

### Recall, corpus: rules of this repository only (no Google stubs) (273 rules)

| method | recall@10 | named rows | section rows | recall@30 | named rows | section rows |
|---|---|---|---|---|---|---|
| BM25 only | 118/301 (39.2%) | 27.4% | 43.8% | 192/301 (63.8%) | 39.3% | 73.3% |
| file glob + tokens | 128/301 (42.5%) | 25.0% | 49.3% | 193/301 (64.1%) | 38.1% | 74.2% |
| baseline | 129/301 (42.9%) | 27.4% | 48.8% | 204/301 (67.8%) | 44.0% | 77.0% |
| granite-embedding-30m-english | 150/301 (49.8%) | 22.6% | 60.4% | 208/301 (69.1%) | 45.2% | 78.3% |
| granite-embedding-30m-english + baseline | 144/301 (47.8%) | 28.6% | 55.3% | 220/301 (73.1%) | 45.2% | 83.9% |
| unixcoder-base | 116/301 (38.5%) | 22.6% | 44.7% | 196/301 (65.1%) | 41.7% | 74.2% |
| unixcoder-base + baseline | 116/301 (38.5%) | 29.8% | 41.9% | 212/301 (70.4%) | 44.0% | 80.6% |
| bge-small-en-v1.5 | 142/301 (47.2%) | 27.4% | 54.8% | 208/301 (69.1%) | 44.0% | 78.8% |
| bge-small-en-v1.5 + baseline | 128/301 (42.5%) | 31.0% | 47.0% | 227/301 (75.4%) | 46.4% | 86.6% |
| random ranking | 25.0% |  |  | 50.3% |  |  |

### granite-embedding-30m-english against the baseline at K=30

Rows hit only by the model: 40; only by the baseline: 39.

### unixcoder-base against the baseline at K=30

Rows hit only by the model: 35; only by the baseline: 46.

### bge-small-en-v1.5 against the baseline at K=30

Rows hit only by the model: 43; only by the baseline: 42.

