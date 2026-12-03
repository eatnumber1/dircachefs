# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A fixture stand-in for the pinned google/styleguide archive, with the
anchor forms of the real cppguide.html, pyguide.md and shellguide.md."""

import os

CPP = """\
<h1>Google C++ Style Guide</h1>
<div id="tocDiv"></div><h2 id="Background">Background</h2>
<p>Intro text.</p>
<h3 id="Self_contained_Headers">Self-contained &amp; Headers <a href=""
id="The_-inl.h_Files"></a></h3>
<p>All header files should be self-contained.</p>
<h5>Decision</h5>
<p>Decision text.</p>
<h2 id="Naming">Naming</h2>
<p>Naming text.</p>
"""

PY = """\
# Google Python Style Guide

<a id="s2-lang"></a>
<a id="2-lang"></a>

## 2 Python Language Rules

<a id="s2.1-lint"></a>
<a id="21-lint"></a>

<a id="lint"></a>

### 2.1 Lint

Run pylint.

<a id="s2.1.1-definition"></a>
<a id="211-definition"></a>

#### 2.1.1 Definition

What it is.

<a id="s2.1.4-decision"></a>

#### 2.1.4 Decision

Decision text, then a fence:

```python
# not a heading
```

<a id="s2.2-imports"></a>

### 2.2 Imports

Imports text.
"""

SHELL = """\
# Shell Style Guide

<a id="s1-background"></a>

## Background

Background text.

<a id="s1.1-which-shell"></a>

### Which Shell to Use

Bash only.
"""


def write(directory, name, text):
    with open(os.path.join(directory, name), "w", encoding="utf-8") as f:
        f.write(text)


def pinned_fixture(directory):
    write(directory, "cppguide.html", CPP)
    write(directory, "pyguide.md", PY)
    write(directory, "shellguide.md", SHELL)
