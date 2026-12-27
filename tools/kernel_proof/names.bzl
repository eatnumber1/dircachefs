# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls on names: the kernel's code of them, and the runs of their proof.

harness_name_calls.cc says what is proved.
"""

load(":kernel_bitcode.bzl", "kernel_bitcode")
load(":proofs.bzl", "stand_in_canary", "stand_in_proof")

# The calls and what is common to all file systems (fs/), ramfs, the boot's
# first mount (init/), the rights of a caller (security/, kernel/), and what
# those call.
_SOURCES = [
    "fs/attr",
    "fs/bad_inode",
    "fs/dcache",
    "fs/file",
    "fs/file_table",
    "fs/filesystems",
    "fs/fs_context",
    "fs/fs_parser",
    "fs/fs_pin",
    "fs/fs_struct",
    "fs/inode",
    "fs/libfs",
    "fs/mnt_idmapping",
    "fs/namei",
    "fs/namespace",
    "fs/nsfs",
    "fs/open",
    "fs/pnode",
    "fs/ramfs/file-nommu",
    "fs/ramfs/inode",
    "fs/stat",
    "fs/super",
    "fs/xattr",
    "init/do_mounts",
    "init/init_task",
    "kernel/capability",
    "kernel/cred",
    "kernel/groups",
    "kernel/locking/mutex",
    "kernel/locking/percpu-rwsem",
    "kernel/locking/rwsem",
    "kernel/nsproxy",
    "kernel/pid",
    "kernel/rcu/sync",
    "kernel/rcu/tiny",
    "kernel/sched/build_utility",
    "kernel/task_work",
    "kernel/time/time",
    "kernel/ucount",
    "kernel/user",
    "lib/atomic64",
    "lib/bitmap",
    "lib/dec_and_lock",
    "lib/errseq",
    "lib/find_bit",
    "lib/idr",
    "lib/llist",
    "lib/lockref",
    "lib/radix-tree",
    "lib/rbtree",
    "lib/refcount",
    "lib/string",
    "lib/xarray",
    "mm/backing-dev",
    "mm/list_lru",
    "mm/util",
    "security/commoncap",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

# And what a release has besides.
_MORE_SOURCES = {
    "6_12": [],
    "6_18": [
        "kernel/nscommon",
        "kernel/nstree",
    ],
    "latest": [
        "fs/failfs",
        "fs/fserror",
        "fs/nullfs",
        "kernel/nscommon",
        "kernel/nstree",
    ],
}

# crux-llvm cannot use a pointer as a number, which the kernel does in these
# places. None changes what a call does, but where the comments say so.
_EDITS = [
    # A hash of a pointer picks one of a table's chains, and a name's hash is
    # salted with its directory's: each search goes on to compare all that it
    # looks for. Here every chain is the first, and there is no salt.
    (
        "fs/dcache.c",
        "s/return in_lookup_hashtable \\+ .*;/return in_lookup_hashtable;/",
    ),
    ("fs/inode.c", "s/return tmp & i_hash_mask;/return 0;/"),
    (
        "fs/namespace.c",
        "s/&(mount(point)?_hashtable)\\[tmp & mp?_hash_mask\\]/\\1/",
    ),
    ("fs/namei.c", "s/init_name_hash\\([^)]+\\)/init_name_hash(NULL)/"),
    (
        "kernel/ucount.c",
        "s/\\(ucounts_hashtable \\+ .*/ucounts_hashtable/",
    ),
    # A pointer that is an errno: name_glue.c has these three.
    (
        "include/linux/err.h",
        "s/return \\(void \\*\\) error;/return kernel_proof_error(error);/",
    ),
    (
        "include/linux/err.h",
        "s/IS_ERR_VALUE\\(\\(unsigned long\\)ptr\\)/" +
        "kernel_proof_is_error(ptr)/",
    ),
    (
        "include/linux/err.h",
        "s/return \\(long\\) ptr;/return kernel_proof_error_of(ptr);/",
    ),
    (
        "include/linux/err.h",
        "s/^#define MAX_ERRNO.*/&\\n" +
        "void *kernel_proof_error(long error);\\n" +
        "bool kernel_proof_is_error(const void *pointer);\\n" +
        "long kernel_proof_error_of(const void *pointer);/",
    ),
    # The two low bits of a descriptor's file say what is to be undone after
    # its use, in a process with more threads than one, or for a file with a
    # position. Where one is set (CLONED_FD), crux-llvm still ends with an
    # error, so nothing is hidden by not looking at them.
    (
        "include/linux/file.h",
        "s/\\(\\(struct file \\*\\)\\(\\(f\\)\\.word & .*/" +
        "((struct file *)(f).word)/",
    ),
    ("include/linux/file.h", "s/fd\\.word & FDPUT_FPUT/0/"),
    # openat's flags. Each that the kernel branches on doubles the paths, and
    # these decide nothing of names. Four get the same value without a branch:
    # the access mode, whose table crux-llvm would search all of memory for;
    # O_SYNC; O_APPEND; and O_NOATIME, which is now looked at only for a caller
    # who may not set it.
    (
        "include/linux/fs.h",
        "s/^#define ACC_MODE\\(x\\) .*/#define ACC_MODE(x) " +
        "(((x) \\& O_ACCMODE) == O_RDONLY ? MAY_READ : " +
        "((x) \\& O_ACCMODE) == O_WRONLY ? MAY_WRITE : " +
        "MAY_READ | MAY_WRITE)/",
    ),
    (
        "fs/open.c",
        "s/if \\(flags & __O_SYNC\\)/" +
        "flags |= (flags \\& __O_SYNC) \\/ (__O_SYNC \\/ O_DSYNC);/",
    ),
    ("fs/open.c", "s/^\t\tflags \\|= O_DSYNC;//"),
    (
        "fs/open.c",
        "s/if \\(flags & O_APPEND\\)/" +
        "acc_mode |= (flags \\& O_APPEND) \\/ (O_APPEND \\/ MAY_APPEND);/",
    ),
    ("fs/open.c", "s/^\t\tacc_mode \\|= MAY_APPEND;//"),
    (
        "fs/namei.c",
        "s/flag & O_NOATIME && (!inode_owner_or_capable\\(idmap, inode\\))/" +
        "\\1 \\&\\& flag \\& O_NOATIME/",
    ),
    # The glue's locks do not know whether they are held.
    ("fs/attr.c", "s/WARN_ON_ONCE\\(!inode_is_locked\\(inode\\)\\);/;/"),
    # And two are lost, which no call here asks for: whether exec closes the
    # descriptor, and what a read or a write makes of the flags.
    ("fs/file.c", "s/flags & O_CLOEXEC\\)/0)/"),
    ("fs/open.c", "s/f_iocb_flags = iocb_flags\\(f\\);/f_iocb_flags = 0;/"),
]

# And what a release needs besides.
_MORE_EDITS = {
    "6_12": [],
    "6_18": [],
    "latest": [
        # A guard that is given no lock notes with the number 1, in place of a
        # lock's address, that it holds, and asks whether that is an errno. Any
        # address does.
        (
            "include/linux/cleanup.h",
            "s/\\.lock = \\(void\\*\\)1/.lock = (void *)\"held\"/",
        ),
        # As the flags in _EDITS: O_EMPTYPATH, which is about an empty name.
        (
            "fs/open.c",
            "s/if \\(flags & O_EMPTYPATH\\)/lookup_flags |= " +
            "(flags \\& O_EMPTYPATH) \\/ (O_EMPTYPATH \\/ LOOKUP_EMPTY);/",
        ),
        ("fs/open.c", "s/^\t\tlookup_flags \\|= LOOKUP_EMPTY;//"),
    ],
}

# Two of LLVM's functions that crux-llvm 0.12 lacks are name_glue.c's, and so
# is the return address, which only the allocator is told. A value that LLVM
# calls poison is any value, and an empty asm that hands back its operand is
# that operand.
_REWRITE = " ".join(["-e '%s'" % expression for expression in [
    "/^declare .*@llvm\\.(u(add|sub)\\.sat\\.i64|returnaddress\\.p0)/d",
    "s/@llvm\\.u(add|sub)\\.sat\\.i64/@kernel_proof_u\\1_sat/g",
    "s/@llvm\\.returnaddress\\.p0\\(/@kernel_proof_returnaddress(/",
    "s/([ ,(])poison([,) ]|$$)/\\1undef\\2/g",
    "s/= (tail )?call i64 asm \"\", \"=r,0,[^\"]*\"\\(i64 " +
    "(range\\([^)]*\\) )?(%[A-Za-z0-9_.]+)\\).*/= add i64 \\3, 0/",
]])

def name_kernel(name, series, tarball, patch, plant = None):
    """kernel_bitcode of the calls on names, for the release `series`."""
    kernel_bitcode(
        name = name,
        edits = _EDITS + _MORE_EDITS[series],
        glue = "name_glue",
        glue_in = "fs",
        patch = patch,
        plant = plant,
        rewrite = " " + _REWRITE,
        sources = _SOURCES + _MORE_SOURCES[series],
        tarball = tarball,
    )

_HOLDS = {
    "nothing": "kNothing",
    "file": "kFile",
    "symlink": "kSymlink",
    "empty_directory": "kEmptyDirectory",
    "full_directory": "kFullDirectory",
}

def _defines(call, layout, holds = None):
    return ["CALL=" + call, "LAYOUT=" + layout] + (
        ["SOURCE_HOLDS=" + holds] if holds else []
    )

def _for_each(run, call, layout, holds = _HOLDS):
    """`RUN_NAME` for each thing that the first name may hold."""
    return {
        "%s_%s" % (run, name): _defines(call, layout, value)
        for name, value in holds.items()
    }

# What has a name that a link can be made of.
_HOLDS_SOMETHING = {
    name: value
    for name, value in _HOLDS.items()
    if name != "nothing"
}

# Each run's defines. Where both names may hold anything, a run is of one thing
# that the first one holds: crux's time grows faster than its paths.
_RUNS = (
    _for_each("rename_in_one_directory", "kRename", "kOneDirectory") |
    _for_each("rename_in_two_directories", "kRename", "kTwoDirectories") |
    _for_each(
        "link_in_one_directory",
        "kLink",
        "kOneDirectory",
        _HOLDS_SOMETHING,
    ) |
    _for_each(
        "link_in_two_directories",
        "kLink",
        "kTwoDirectories",
        _HOLDS_SOMETHING,
    ) |
    _for_each("make_in_two_directories", "kMake", "kTwoDirectories") |
    _for_each("create_in_two_directories", "kCreate", "kTwoDirectories") |
    _for_each("unlink_in_one_directory", "kUnlink", "kOneDirectory") |
    _for_each("unlink_in_two_directories", "kUnlink", "kTwoDirectories") |
    {
        "rename_into_the_first": _defines("kRename", "kSecondInFirst"),
        "rename_onto_its_directory": _defines("kRename", "kFirstInSecond"),
        "rename_into_a_removed_directory": _defines(
            "kRename",
            "kSecondRemoved",
        ),
        "rename_from_a_removed_directory": _defines(
            "kRename",
            "kFirstRemoved",
        ),
        "rename_to_itself": _defines("kRename", "kOneName"),
        "link_into_the_first": _defines("kLink", "kSecondInFirst"),
        "link_into_a_removed_directory": _defines("kLink", "kSecondRemoved"),
        "link_of_a_removed_object": _defines("kLink", "kObjectRemoved"),
        "make_in_a_removed_directory": _defines("kMake", "kSecondRemoved"),
        "create_in_a_removed_directory": _defines("kCreate", "kSecondRemoved"),
        "unlink_in_the_first": _defines("kUnlink", "kSecondInFirst"),
        "unlink_in_a_removed_directory": _defines("kUnlink", "kSecondRemoved"),
        "unlink_of_a_names_directory": _defines("kUnlink", "kFirstInSecond"),
    }
)

# The runs in which a call can be done. In the others, none is, and they reach
# only a refusal.
_NEVER_DONE = [
    "link_in_one_directory_empty_directory",
    "link_in_one_directory_full_directory",
    "link_in_two_directories_empty_directory",
    "link_in_two_directories_full_directory",
    "rename_in_one_directory_nothing",
    "rename_in_two_directories_nothing",
    "rename_into_the_first",
    "rename_onto_its_directory",
    "rename_into_a_removed_directory",
    "rename_from_a_removed_directory",
    "link_into_the_first",
    "link_into_a_removed_directory",
    "link_of_a_removed_object",
    "make_in_a_removed_directory",
    "create_in_a_removed_directory",
    "unlink_in_a_removed_directory",
]

def _reaching(defines):
    """Defines of an input with which a call of `defines` can be done."""
    unlink = "CALL=kUnlink" in defines
    holds = ["TARGET_HOLDS=" + ("kFile" if unlink else "kNothing")]
    if not [d for d in defines if d.startswith("SOURCE_HOLDS=")]:
        holds.append("SOURCE_HOLDS=" + ("kNothing" if unlink else "kFile"))
    if "CALL=kCreate" in defines:
        holds.append("FLAGS=O_RDWR")
    return holds

def name_proofs(name, kernel, vacuity):
    """`NAME_RUN_proof_test` for each run, over `kernel`.

    With `vacuity`, also the `NAME_RUN_vacuity_END_test` of each.
    """
    for run, defines in _RUNS.items():
        reached = ["refused"] if run in _NEVER_DONE else ["done", "refused"]
        stand_in_proof(
            name = "%s_%s" % (name, run),
            calls = "name_calls",
            defines = defines,
            kernel = kernel,
            reached = reached if vacuity else [],
            vacuity_defines = _reaching(defines),
        )

def name_canary(
        name,
        kernel,
        run,
        what = "as-the-stand-in",
        plant = None,
        flags = None):
    """stand_in_canary of the run `run`.

    For a check of calls that are not refused, no allocation is, which takes a
    tenth of the time. `flags` are those of an openat that shows the break.
    """
    refusals = [] if what.endswith("-refused") else ["NEVER_REFUSED"]
    stand_in_canary(
        name = name,
        calls = "name_calls",
        defines = _RUNS[run] + refusals + (
            ["FLAGS=" + flags] if flags else []
        ),
        kernel = kernel,
        plant = plant,
        what = what,
    )
