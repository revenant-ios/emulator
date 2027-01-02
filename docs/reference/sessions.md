# Sessions in the app and on the command line

The facts here come from `src/app_mac/Sources` (the app), `src/session_client` (the client library), `src/supervisor`
(the process that owns a session) and `src/cli` (the command line and MCP).

## Ended and lost

A session sends one of two events on its control socket:

* `bye`: the session has ended. The supervisor sends it once, when the session stops.
* `closed`: the socket has ended. The client library sends it whenever the socket ends, for any reason. The
  supervisor drops a client that has fallen more than 8 MB behind, for example after the Mac slept, so `closed`
  does not mean the session ended.

The app decides with one function, `SessionLink` (`src/app_mac/Sources/SessionLink.swift`), which the thumbnail
feed and the session window share. A session is gone only when the sessions folder has no record for it, or its
record has no pid, or its process is dead. A failed query of the sessions folder is not proof that it is gone.

## The session window

* A session window shows the last picture it had while its socket is down.
* A lost socket (`closed`, or a read error) makes the window reconnect. The waits are 1, 2, 4, 8, 16 and then 30
  seconds; the wait starts again from 1 after the window has connected.
* The window ends (`The session has ended.`) only when `SessionLink` finds the session gone. Until then it keeps
  trying.
* A window that is hidden or minimised does not ask for frames, and asks again when it is visible.

## Thumbnails in the grid

A cell's thumbnail follows the same rules. `bye` stops the feed for that session. `closed` reconnects with the same
back-off, and the delay starts again after a frame arrives. A session that refuses its first connections gets its
picture as soon as it answers.

## Downloads in New Session

The sheet lists each release by device. A row has one of these states:

| State | Shown as | Click, Return or Space |
| --- | --- | --- |
| not downloaded | a download mark and the download size | starts the download |
| downloading | a ring of the bytes so far, the bytes of the total, and a stop button | stop (asks nothing); the row says `Stopping…` until the download ends |
| downloaded | a check mark and the size on disk | starts a session |

When a download ends, the row reads the firmware list again:

* Installed: the status line says `Downloaded iOS X`.
* Cancelled: the status line says the download was cancelled and the partial file is kept.
* Failed: the sheet shows the release and the reason in red, above the footer, until the next download starts. If the
  sheet has been closed, the failure is an alert on the session grid.

Downloads belong to the app, not to the sheet. Closing the sheet does not stop one, and reopening the sheet shows the
running download. Quitting the app stops a running download, so the app asks first.

## `log --follow`

`revenant-emulator log --follow [--for SECONDS]` prints the session's log lines as they come. Its exit status:

| exit | when | stderr |
| --- | --- | --- |
| 0 | `--for` ran out | nothing |
| 0 | the session sent `bye` | `the session has ended` |
| 5 | the socket closed first | `error: the connection to the session was lost; the session may still be running` |
| 2, 3, 4 | usage, no session, no reply | as for any command |

Without `--for` the command follows until `bye` or a lost socket. MCP has no follow operation. The client library gives
the same words for a lost connection during a request or a settle, and MCP returns them as errors:
`the connection to the session was lost`.

## Exit codes of the command line

| exit | meaning |
| --- | --- |
| 0 | ok |
| 1 | refused, or failed |
| 2 | usage |
| 3 | no session matches |
| 4 | timeout: the session did not reply |
| 5 | system, or a lost connection |
