// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Texts that stand in for the pinned google/styleguide archive, with the forms
// of anchor that the real files have.
#ifndef DCFS_TOOLS_TESTONLY_PINNED_GUIDES_FIXTURE_H_
#define DCFS_TOOLS_TESTONLY_PINNED_GUIDES_FIXTURE_H_

#include <string_view>

namespace dcfs {

inline constexpr std::string_view kFixtureCppGuide =
    R"html(<h1>Google C++ Style Guide</h1>
<div id="tocDiv"></div><h2 id="Background">Background</h2>
<p>Intro text.</p>
<h3 id="Self_contained_Headers">Self-contained &amp; Headers <a href=""
id="The_-inl.h_Files"></a></h3>
<p>All header files should be self-contained.</p>
<h5>Decision</h5>
<p>Decision text.</p>
<h2 id="Naming">Naming</h2>
<p>Naming text.</p>
)html";

inline constexpr std::string_view kFixturePythonGuide =
    R"md(# Google Python Style Guide

<a id="s2-lang"></a>
<a id="2-lang"></a>

## 2 Python Language Rules

<a id="lint"></a>
<a id="s2.1-lint"></a>

<a id="21-lint"></a>

### 2.1 [Lint](#lint)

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
)md";

inline constexpr std::string_view kFixtureShellGuide =
    R"md(# Shell Style Guide

<a id="s1-background"></a>

## Background

Background text.

<a id="s1.1-which-shell"></a>

### Which Shell to Use

Bash only.
)md";

}  // namespace dcfs

#endif  // DCFS_TOOLS_TESTONLY_PINNED_GUIDES_FIXTURE_H_
