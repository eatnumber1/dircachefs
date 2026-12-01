# Overlay capture provenance limitation

`ltp-overlay-red-at-a95c6524e.log` and
`ltp-overlay-green-at-37a879319.log` were committed without headers.
Neither records the command, working directory, exit status or date in a
capture header. Their filenames are not substitutes for those fields.

The original bytes are left unchanged. The missing metadata cannot be
reconstructed as test-time evidence, so neither capture meets
`docs/rules/process/evidence-from-captures.md`'s header requirement. This
note records the limitation; it does not retroactively certify the runs.
