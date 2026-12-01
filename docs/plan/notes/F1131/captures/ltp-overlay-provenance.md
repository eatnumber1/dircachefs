# Overlay capture provenance limitation

`ltp-overlay-red-at-a95c6524e.log` was committed without a header.
It records neither the command, working directory, exit status nor date in a
capture header. Its filename is not a substitute for those fields.

The original bytes are left unchanged. The missing metadata cannot be
reconstructed as test-time evidence, so the capture does not meet
`docs/rules/process/evidence-from-captures.md`'s header requirement. This
note records the limitation; it does not retroactively certify the runs.
