# Coverage (fixture)

## Gaps that cannot be covered

| File | Not a table of exemptions | because it is under another heading |
|---|---|---|
| dcfs/widget.cc | `Elsewhere()` | never read |

## Exempt changed lines

Prose before the table is ignored.

| File | Text of the line | Reason |
|---|---|---|
| `dcfs/widget.cc` | `Unreachable()` | the kernel never returns this |
| dcfs/widget.cc | `a \| b` | an escaped pipe belongs to the cell |
| dcfs/fresh.cc | (no coverage record) | linked only into a binary no test runs |

## Known coverage artifacts

| File | Not a table of exemptions | either |
|---|---|---|
