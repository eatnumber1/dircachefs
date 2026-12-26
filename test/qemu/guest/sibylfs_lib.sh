# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# The SibylFS wrapper and the gates of its differential test (step 12.18b),
# sourced by guest/sibylfs.sh and guest/sibylfs_selftest.sh after lib.sh, and
# by test/qemu/sibylfs_lib_test.sh on the host.
#
# SibylFS (third_party/sibylfs/README.md) is a 2015 executable specification
# of POSIX file systems. fs_test_posix runs a script of system calls on a real
# file system and prints the trace of what it saw; fs_test_check says whether
# the model allows that trace. The checker always exits 0 and says its verdict
# in one line, "# trace accepted" or "# trace not accepted", so
# sibylfs_check turns that line into an exit status.
#
# A verdicts file has one "<script> <dcfs> <backing>" line per script, each
# verdict a sibylfs_check status: 0 accepted, 1 rejected, 2 no verdict. What is
# said of them is guest/sibylfs_report.h's.

# sibylfs_check TRACE OUT: checks TRACE against the model (Linux flags, process
# 1 a superuser, as fs_test_posix runs it) and keeps what the checker said in
# OUT. Returns 0 if the model allows the trace, 1 if it does not, and 2 if the
# checker printed neither verdict (a trace it could not parse, a crash).
sibylfs_check() {
  "${SIBYLFS_CHECK:-/sibylfs/bin/fs_test_check}" -arch linux --root "$1" \
    >"$2" 2>&1
  if grep -qx '# trace accepted' "$2"; then
    return 0
  fi
  if grep -qx '# trace not accepted' "$2"; then
    return 1
  fi
  return 2
}

# sibylfs_run SCRIPT ROOT TRACE: runs the SibylFS script SCRIPT on the file
# system ROOT is on, in the new directory ROOT (fs_test_posix refuses one that
# exists), writing the trace it saw to TRACE and what it said on stderr to
# $SIBYLFS_LOG. Returns its exit status.
sibylfs_run() {
  "${SIBYLFS_POSIX:-/sibylfs/bin/fs_test_posix}" -arch linux -r "$2" \
    -tmp "$SIBYLFS_TMP" "$1" >"$3" 2>>"$SIBYLFS_LOG"
}

# sibylfs_install_account_commands: puts useradd, userdel, groupadd and
# groupdel in /bin, and the users and groups files (as InstallPjdfstest does)
# where they are missing. fs_test_posix makes the users and groups that a
# script names by running useradd -s /bin/false NAME and groupadd NAME, puts
# a user in a group (add_user_to_group) with adduser NAME GROUP, and undoes
# them with userdel and groupdel; it reads the numbers back from the files.
# The guest's busybox has none of these (and there is no shadow-utils), so
# the shims write the two files; the numbers come from a counter file, one
# more at each call, so no two accounts share one. A user gets a group of its
# own name, as useradd gives it.
sibylfs_install_account_commands() {
  mkdir -p /etc /bin
  [ -s /etc/passwd ] || printf '%s\n' 'root:x:0:0:root:/:/bin/sh' \
    'nobody:x:65534:65534:nobody:/:/bin/false' >/etc/passwd
  [ -s /etc/group ] || printf '%s\n' 'root:x:0:' 'nobody:x:65534:' >/etc/group
  sf_next='n=$(cat /etc/sibylfs_id 2>/dev/null || echo 1000)
echo $((n + 1)) >/etc/sibylfs_id'
  sibylfs_shim useradd "$sf_next"'
echo "$3:x:$n:" >>/etc/group
echo "$3:x:$n:$n::/:$2" >>/etc/passwd'
  sibylfs_shim adduser 'sed -i "/^$2:/{/:\$/s/\$/$1/;t;s/\$/,$1/}" /etc/group'
  sibylfs_shim userdel 'sed -i "/^$1:/d" /etc/passwd /etc/group'
  sibylfs_shim groupadd "$sf_next"'
echo "$1:x:$n:" >>/etc/group'
  sibylfs_shim groupdel 'sed -i "/^$1:/d" /etc/group'
}

# sibylfs_shim NAME BODY: the script /bin/NAME, whose body is BODY.
sibylfs_shim() {
  printf '#!/bin/sh\n%s\n' "$2" >"/bin/$1" # helper-name-ok: a shim
  chmod +x "/bin/$1" # helper-name-ok: a shim
}

# sibylfs_forget_accounts: removes the users and groups fs_test_posix made for
# the scripts' User_id and Group_id (fs_user_N, fs_group_N) and did not
# remove: a script that dies halfway (adhoc_destroy_process does) skips its
# userdel, and the next script's useradd then fails.
sibylfs_forget_accounts() {
  sed -i '/^fs_user_[0-9]*:/d' /etc/passwd
  sed -i '/^fs_\(user\|group\)_[0-9]*:/d' /etc/group
}

# sibylfs_spec_valid SPEC: whether SPEC is a script selection
# sibylfs_scripts understands: a comma-separated list, none of it empty, of
# "adhoc" and "K/N" with K and N decimal numbers and K below N (so N is not
# 0). Without this a typo or a shard that does not exist selects nothing, and
# a run of the remaining part (or of nothing, once the gates are satisfied)
# passes.
sibylfs_spec_valid() {
  awk -v spec="$1" '
    BEGIN {
      n = split(spec, token, ",")
      for (i = 1; i <= n; i++) {
        if (token[i] == "adhoc") {
          continue
        }
        if (token[i] !~ /^[0-9]+\/[0-9]+$/) {
          exit 1
        }
        split(token[i], kn, "/")
        if (kn[1] + 0 >= kn[2] + 0) {
          exit 1
        }
      }
      exit (spec == "")
    }'
}

# sibylfs_scripts SPEC: reads the member names of the suite's tarball on stdin
# and prints the names of the scripts SPEC (sibylfs_spec_valid) selects, one
# per line, in a fixed order. "adhoc" selects the hand-written scripts
# (adhoc_*) and "K/N" every Nth of the generated scripts, starting at the Kth:
# shard K of N. A script the checker alone reads (-check-int.trace), and the
# .tmpl directories' copies of the hand-written ones, are not selected.
sibylfs_scripts() {
  grep -e '-int\.trace$' | grep -v -e '-check-int\.trace$' -e '\.tmpl/' |
    sort |
    awk -v specs="$1" '
      BEGIN { n_specs = split(specs, spec, ",") }
      {
        base = $0
        sub(".*/", "", base)
        if (base ~ /^adhoc_/) {
          adhoc = 1
        } else {
          adhoc = 0
          generated++
        }
        for (i = 1; i <= n_specs; i++) {
          if (spec[i] == "adhoc" && adhoc) {
            print
            break
          }
          split(spec[i], kn, "/")
          if (!adhoc && kn[2] != "" && (generated - 1) % kn[2] == kn[1]) {
            print
            break
          }
        }
      }'
}
