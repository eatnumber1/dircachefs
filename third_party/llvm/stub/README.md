# An empty directory for the stub repositories

`new_local_repository` wants a directory for each stub of `MODULE.bazel`
(`llvm_zlib`, `llvm_zstd`, `pfm`); the stubs have no sources, so they all
point here, and this file is the only thing in it. `source_overlay_test`
fails if anything else appears. See `../README.md`, "The source overlay".
