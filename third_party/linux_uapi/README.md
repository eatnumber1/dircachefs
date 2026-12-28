# linux_uapi: the kernel's FUSE protocol header

The header that dcfs speaks, `include/uapi/linux/fuse.h`, is pinned in fusewire
(`third_party/linux_uapi/README.md` of github.com/eatnumber1/fusewire, which has
its version and its licence), with the same file of each kernel that
`@fusewire//fusewire:fuse_layout_test` compares it with.

`:pin_is_kernel_*_test` hold that those are the headers of the kernels that this
repository builds, and `:pin_is_newest_kernel_test` that the header itself is
the newest one's, byte for byte. When a kernel bump makes one fail, move the
pins in fusewire by its README and take its new commit in `MODULE.bazel`.
