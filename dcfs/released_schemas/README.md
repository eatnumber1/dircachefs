# The schemas that releases have made

A copy of `dcfs/schema.sql` as each release has it, by schema version:
`schema_v20.sql`. The release's commit, whose `dcfs/version.h` has no `-dev`,
adds the one of its version, if it is not here yet. A file here is never
changed.

`//dcfs:schema_steps_test` makes a database of each, takes the steps of
`dcfs/migrate.h` (`kSchemaSteps`), and holds the result to `schema.sql`. So a
change of `schema.sql` after a release fails until it raises `kSchemaVersion`
and adds a step from the version before.

None is here before v0.3.0, the first release whose caches an update keeps
(russ, 2026-12-24: "Yes after v0.3").
