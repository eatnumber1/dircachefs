# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What llvm_library (overlay.bzl) does to the compiles of the source overlay.

An analysis test: it reads the actions Bazel would run and compiles nothing.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")

_Compiles = provider(fields = {
    "all": "depset of the first output of each C++ compile",
    "dotd": "depset of the dependency files (.d) the compiles of LLVM write",
})

def _compiles_impl(target, ctx):
    deps = []
    for name in dir(ctx.rule.attr):
        value = getattr(ctx.rule.attr, name)
        deps += [
            dep[_Compiles]
            for dep in (value if type(value) == "list" else [value])
            if type(dep) == "Target" and _Compiles in dep
        ]
    outputs = [
        action.outputs.to_list()
        for action in target.actions
        if action.mnemonic == "CppCompile"
    ]
    return [_Compiles(
        all = depset(
            [files[0].path for files in outputs],
            transitive = [dep.all for dep in deps],
        ),
        dotd = depset(
            [
                file.path
                for files in outputs
                for file in files
                if file.extension == "d" and "llvm-project/" in file.path
            ],
            transitive = [dep.dotd for dep in deps],
        ),
    )]

_compiles = aspect(
    implementation = _compiles_impl,

    # Every attribute: the generators LLVM runs (tablegen) are not `deps`.
    attr_aspects = ["*"],
    apply_to_generating_rules = True,
)

def _no_dotd_impl(ctx):
    env = analysistest.begin(ctx)
    compiles = analysistest.target_under_test(env)[_Compiles]

    # The aspect reached LLVM's own compiles, or the next check says nothing.
    asserts.true(env, len(compiles.all.to_list()) > 100, "too few compiles")
    asserts.equals(env, [], compiles.dotd.to_list()[:3])
    return analysistest.end(env)

no_dotd_test = analysistest.make(
    _no_dotd_impl,
    doc = "No compile of LLVM below the target writes a dependency file.",
    extra_target_under_test_aspects = [_compiles],
)
