# Overlay capture provenance limitation

`ltp-overlay-red-at-a95c6524e.log` was committed without a header.
It records neither the command, working directory, exit status nor date in a
capture header. Its filename is not a substitute for those fields.

The original bytes are left unchanged. The missing metadata cannot be
reconstructed as test-time evidence, so the capture does not meet
`docs/rules/process/evidence-from-captures.md`'s header requirement. This
note records the limitation; it does not retroactively certify the runs.

`ltp-initramfs-red.log` has the same limitation: it was committed by
35226cd95 without a capture header, and starts at the Bazel line
`INFO: Invocation ID`. Its command, working directory, exit status and
date are not recorded. The failing test it shows is
`LtpLocksInitramfs.EveryCaseIsInTheGuestBesideTheDaemon`. The bytes are
left unchanged, and the note does not certify the run.
