# EXPERIMENT (klee-llvm22): the files of KLEE 3.3, by directory. The libraries
# are in //tools/klee_port. This file stays as it is: changing it fetches the
# repository again.
package(default_visibility = ["//visibility:public"])

exports_files(glob(["**"]))

filegroup(name = "include", srcs = glob(["include/**"]))

[
    filegroup(
        name = "lib_" + d,
        srcs = glob(["lib/" + d + "/*"], exclude = ["lib/" + d + "/CMakeLists.txt", "lib/Module/*Legacy.cpp"]),
    )
    for d in ["Basic", "Support", "Expr", "Solver", "Module", "Core"]
]

filegroup(name = "tools_klee", srcs = glob(["tools/klee/*"]))

filegroup(name = "runtime", srcs = glob(["runtime/**"]))
