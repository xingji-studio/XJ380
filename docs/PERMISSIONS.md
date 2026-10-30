# Process permissions and consent

Include `xapi.h` or `xtuiapi.h`. The public spelling `UserPermisson` is intentional.
The structure contains seven boolean fields, in this exact order:

| Field | Code | Failure bit |
| --- | --- | --- |
| `ReadFile` | R | 6 |
| `WriteFile` | W | 5 |
| `ChangeSettings` | CS | 4 |
| `VisitAnotherDir` | NV | 3 |
| `VisitSysDir` | SV | 2 |
| `ReadSysFile` | SR | 1 |
| `WriteSysFile` | SW | 0 |

The integer mask is packed explicitly, independently of structure layout.
`0b0100000` means W failed; zero means every requested permission is present.
Negative values are interface errors, such as `-EINVAL`, `-EFAULT` or `-ENOMEM`.
An unsuccessful change between named types with identical permission sets can
return `-EACCES`, because there is no missing permission bit to report.

```cpp
int xapi_LiftPermissions(UserType ut);
int xapi_GetCurrentPermissions(UserPermisson *up);
int xapiRequestPermissions(UserPermisson up);
```

`GetCurrentPermissions` returns zero and copies the caller's effective set into
`*up`, or returns a negative error for an inaccessible buffer. Named types use
`art-design/文件权限.csv`: Root/System have all seven rights, Admin has R/W/CS/NV/SV,
and Visitor initially has R/W. Visitor's NV entry is optional and starts disabled.
Custom reads the process-owned `UserInfo.user_prms`.

`LiftPermissions` changes to a lower/equal named grade immediately. For Custom,
a target set contained in the existing set also changes immediately. A named
grade above a named login account's grade fails without a dialog. Other
increases ask for consent in one dialog. Custom comparisons use sets; bits the
login account cannot grant are skipped and returned as failures. Passing Custom
materializes the caller's existing effective set as Custom, without adding rights.
This interface changes software authorization, not CPU privilege level (CPL).

`xapiRequestPermissions` is additive. Only requested N-to-Y bits are considered;
only bits held by the login account can be offered for approval. Each eligible
bit gets a separate dialog, in R/W/CS/NV/SV/SR/SW order. Denial continues to the
next bit. The result reports requested bits still absent, including unavailable,
denied and cancelled bits. Approved bits are ORed into the existing set and the
process becomes Custom. A partial named elevation also becomes Custom.

All calls share one FIFO. A multi-bit call retains its place until all its
confirmations finish. Waiting callers sleep with scheduling enabled. The kernel
owns metadata and authorization; the graphics module receives only a value
snapshot and returns a unique prompt token. Dialogs use a reserved system sheet
above every ordinary/IME layer and below the mouse. The direct framebuffer debug
overlay pauses while authorization requests are outstanding. Keyboard input and global
shortcuts are suppressed while the dialog is visible. Approval requires a fresh
mouse press and release inside the same button; Enter never implicitly approves.
Without an available graphics backend, requests return unfulfilled bits without
waiting indefinitely.

Every process owns a credential snapshot. Threads share it; fork copies it; exec
retains permissions but invalidates pending consent for the previous image.
Login changes invalidate outstanding consent and affect the ceiling for new
requests. They never intersect or revoke existing process permissions. Explicit
`LiftPermissions` downgrades remain intentional replacements. Thread teardown
withdraws and frees its outstanding requests before its TCB is destroyed.

The VFS boundary used by native and POSIX I/O checks the effective set on each
operation, including already-open descriptors. NV controls access outside
`/users/<owner>` (with traversal through `/` and `/users` allowed). Protected
system trees are `/system`, `/config`, `/boot`, and `/mod`: visiting needs SV,
reading files needs SR, and mutations need SW, alongside ordinary R/W checks.
Shared UI assets under `/system/resources`, `/system/icon`, `/system/font`,
`/system/theme` and `/system/foxland` are readable with R/SV without SR; mutations
still require SW. This preserves normal Admin desktops and application rendering.
Writing system configuration also needs CS. Checks use resolved node paths as
well as supplied paths; existing IME privacy/raw-device restrictions still apply.
The fixed account database is accessed through a scoped kernel authentication
service, so account login does not require granting applications raw SR access.
Global input settings, wheel settings, clock flushing and power actions require CS.
User preferences remain in `/users/<owner>`.

Syscall numbers 7496, 7497 and 7498 are reserved for these three APIs. The request
wrapper sends a packed mask, rather than relying on small-structure register ABI.
Previously published `xapi_GetCurrentUser` structure layout is unchanged; it now
reports the caller's process identity, not the mutable login account.

Host validation:

```sh
python3 -m unittest discover -s tests -p test_permissions.py
python3 -m unittest discover -s tests -p test_sheet_damage.py
python3 tools/gen_ninja.py --out build.ninja
ninja -f build.ninja all
```

Runtime validation must cover login/desktop startup, modal placement, fresh-click
handling, two callers queuing, mixed approvals and denials, login changes,
process exit and repeated ordinary application launches. Build success alone
does not validate those interactions.
