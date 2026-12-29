# Architecture

This page explains how DirHatch is put together. It is kept short and up to
date; if you change how the parts talk to each other, update it in the same
pull request.

## Processes

DirHatch runs as two processes:

```
┌──────────────────────────┐   stdin / stdout    ┌──────────────────────────┐
│ Desktop app (Qt, C++)    │ ◄─────────────────► │ Core (Go)                │
│ windows, panels, input   │   framed protobuf   │ file systems, SSH,       │
│                          │                     │ transfers, background    │
│                          │ ◄── stderr (logs) ─ │ jobs                     │
└──────────────────────────┘                     └──────────────────────────┘
```

- **Desktop app** (`apps/desktop/`): the Qt Widgets user interface. It shows
  state and sends user actions. It holds no business logic.
- **Core** (`core/`): a Go program started by the desktop app as a child
  process. It does all real work: file systems, SSH, copying, and so on.
  File contents never pass through the desktop app, except for the
  built-in viewer and editor (see [Viewer and editor](#viewer-and-editor-f3-f4)).

### Messages

- The two processes talk over the core's stdin and stdout. No network port
  or socket is opened.
- Each message is a protobuf `Envelope` (schema in
  [`proto/dirhatch/ipc/ipc.proto`](proto/dirhatch/ipc/ipc.proto)), prefixed
  with its size as a 4-byte big-endian integer. One message is at most 16 MiB;
  bigger data is sent in pages.
- Kinds of messages: request (app → core), events (core → app, zero or more
  while a request runs), response (core → app, exactly one per request, after
  its events), and cancel (app → core). Every request has an ID, so many can
  run at the same time.
- In the app, `CoreClient::call()` sends a request and returns a `CoreCall`
  that emits the request's events and then its response.
- The first request is `hello`. It carries the app's build ID, and the core
  refuses to work with an app from a different build. Both sides always ship
  together, so this protocol has no compatibility version.
- The core writes logs to stderr. The app adds them to its own log under the
  `dirhatch.core` category.

### Failures

- The app never waits for the core on the UI thread. Answers arrive as
  signals.
- If the app closes stdin (it quit or crashed), the core exits.
- The app sends a heartbeat `ping` every 5 seconds. If the core does not
  answer within 15 seconds, the app reports it as not responding and offers
  to restart it.
- If the core crashes, the app shows an error and offers a restart.
- Requests that were running when the core stopped end with the error code
  `core_lost`: their result is unknown. After a restart both panels reload.

## Windows and tabs

A window (`MainWindow`) has tabs. Each tab is a `Workspace`: two file panels,
their terminals, the command line, and a status bar. Tabs are independent:
each has its own `ConnectionManager` (SSH connections), shells, copies, and
root mode, so a root shell in one tab never gives root rights to another.
All windows share one core.

- The tab bar sits above the panels and shows from two tabs on. A tab shows
  `user@host:folder` for the active panel, like a shell prompt: the host is
  `local` for this computer, or the server's name as typed or its
  `~/.ssh/config` alias (without the port). The user is the one DirHatch
  logs in as, or the terminal's after `sudo -s`, `sudo -i`, or `su` there
  (the hooks report it; see [Root mode](#root-mode-sudo--s-in-the-terminal)).
  Root tabs have red text. Long titles are cut in the middle. The tooltip
  shows both panels' locations. Tabs can be moved with the mouse.
- When the tabs do not fit, buttons at the left and right ends of the tab bar
  scroll it. Qt styles put both buttons at the right end; a proxy style on
  the tab bar moves the left one (`TabBarStyle` in `mainwindow.cpp`), and
  `QTabBar` itself shows the tabs between them.
- File menu: New Window (Ctrl+N; Cmd+N on macOS) and New Tab (Ctrl+T) open
  the home folder in both panels. New Window with Current Tabs (Ctrl+Shift+N)
  opens the window's tabs again, and New Tab with Current Panels
  (Ctrl+Shift+T) the current tab's folders, on servers too (each tab
  connects on its own). A tab's shell starts in its active panel's folder.
- Window menu: Show Previous Tab and Show Next Tab go round: Cmd+Shift+[ and
  Cmd+Shift+] on macOS; Ctrl+Shift+[ and ], or Ctrl+Shift+Tab and Ctrl+Tab,
  elsewhere. Each action has one key sequence per key: Qt finds two
  sequences that match the same keys ambiguous and runs neither (on macOS,
  Cmd+Shift+] also matches Cmd+}). Ctrl+Shift+Tab, not Ctrl+Shift+Backtab,
  because Windows reports Shift+Tab as Tab.
- A tab moves to another window as it is: the `Workspace` widget changes its
  parent, so its shells, connections, copies, and editor keep running.
  Dragging a tab out of the tab bar (a bar's height away) takes it from
  `QTabBar`, which only moves tabs within the bar: dropped on another window
  it goes there (at the tab under the mouse, if over that tab bar), dropped
  outside all windows it opens in a new window there, and Esc cancels.
  Window → Move Tab to New Window does the same from the menu. A window whose
  last tab moves away closes.
- Close Tab (Ctrl+W) and Close Window (Ctrl+Shift+W) ask first. So does the
  window's close button; quitting the app does not. "Don't ask again" in the
  question turns it off (setting `window/askBeforeClosing`), and the File
  menu item Ask Before Closing Tabs and Windows turns it on again. Closing
  the last tab closes the window. An editor with unsaved changes asks to save
  them before its tab or window closes.
- A tab that is not shown never takes the keyboard focus (Qt would give it
  to a hidden widget); the widget gets it when the tab is shown.
- On Windows and Linux, the terminal gets Ctrl keys first (Ctrl+W deletes a
  word in the shell); use these commands from the panels or the menu there.

## File panels

- Each panel shows one folder through a `DirectoryModel`. The model sends a
  `list_dir` request; the core answers with a `list_dir_started` event once the
  folder is open, then the entries in pages (a small first page so rows appear
  at once, then larger ones), then the response.
- The model merges each page into sorted order (folders first, then names
  ignoring case) without moving the current row to another entry.
- The panel switches to a new folder only when the core reports it opened.
  If opening fails, the previous folder stays on screen with the error in the
  status line.
- Opening another folder cancels the listing that is still running.
- The core builds all paths (`path` + `child`, where `child` may be `..`),
  so the app never joins paths itself.
- Quick search (Ctrl+S; on macOS the Control key, as for all terminal-style
  shortcuts, see `apps/desktop/src/keys.h`): a field at the bottom of the
  panel. The cursor jumps to the first loaded entry whose name starts with
  the text, ignoring case; Down and Up go to the next and previous match.
  Enter or Esc closes the field and leaves the cursor there.
- Alt+O (Option+O on macOS) opens the folder under the cursor in the other
  panel (`..`: the parent; a file: this folder), and Alt+I opens this
  panel's folder there, on the same server too. The keyboard stays in the
  active panel. `Workspace` takes these keys before the command line,
  because Option+O types "ø" on macOS. `isAltLetter()` in `keys.h` also
  matches the physical key on macOS and Windows, so they work with other
  keyboard layouts.

- View → Count Folder Sizes (Alt+Shift+Enter, ⌥⇧↩ on macOS) shows what is in
  the marked folders, or in all folders if none is marked, in the Size
  column. The model sends one `measure` request (see
  [Properties](#properties-cmdi-altenter)) for each folder, four at a time,
  so each folder has its own size and errors. Count Folder Under Cursor
  (Ctrl+Space as in Midnight Commander, ⌥↩ on macOS, where the system uses
  Ctrl+Space) does it for one folder, marked or not; several presses on
  different folders add up.
  - `…` is still being counted, `≥` means that something in the folder could
    not be read, and `?` that nothing could. Links to folders are not counted.
  - Esc, or opening another folder, stops counting. Reading the folder again
    (also after a copy or delete) forgets the sizes, so they are never out of
    date.
  - Sorted by size, counted folders go by their size, still before the files.
    They move only when all are done.

`apps/desktop/tests/bench_listing` measures a panel with a 100,000-entry
folder: time to first rows, the longest UI freeze, and how fast it switches
away while loading. Run it from a release build.

## Window modes

Ctrl+O switches a tab between two modes (`Workspace`):

- **Panels mode** (the default): the terminal is hidden and a command line
  (`CommandLine`) sits under the panels. The panel keeps the keyboard focus;
  an event filter passes typed text and line editing keys to the command
  line, while arrows, Page Up/Down, Tab, and Enter, Home, or End on an empty
  line stay with the panel (Home and End go to the first and last entry).
  Backspace on an empty line does nothing, so a stray press does not leave
  the folder. Ctrl+Enter adds the name under the cursor,
  quoted for the shell.
  - Enter runs the line in the hidden shell of the active panel's location
    (`TerminalSession::runCommand`): it is typed at an empty prompt, like a
    command the user typed, so it is in the shell's history. If the shell is
    still changing to the panel's folder, the command waits for that prompt.
    If a program runs or the shell's line has text, nothing is sent and the
    terminal opens.
  - The next prompt mark ends the command. If it still runs after a second,
    the terminal opens in the whole window (an editor, `top`, a password
    prompt) and closes again when the prompt is back. Shells without hooks
    give no prompt mark: the terminal opens at once.
  - `cd` in a command moves the panel through panel sync.
- **Terminal mode**: the terminal is shown, in the whole window or under the
  panels (the button in its top right corner). Ctrl+` moves between the
  panels and the terminal; moving to the panels from a full-window terminal
  shows them again. Panel sync works both ways, as described below.

## Themes

A theme sets the colors of the main window. Menus, dialogs, scroll bars, and
the title bar stay native and only follow light or dark.
[docs/themes.md](docs/themes.md) describes themes for users.

- `Theme` (`theme.h`) holds one color for each `ThemeColor`. The macro
  `DIRHATCH_THEME_COLORS` lists them with their names in theme files, so a
  new color needs a line there, one in each file in `apps/desktop/themes/`,
  and one in `docs/themes.md`.
- The built-in themes are JSON resources in the same format as users' files.
  `Theme::builtIns()` lists them, the two default themes first. "System
  Colors" is made from the operating system's palette.
- Colors that are missing or wrong in a file come from the default theme
  with the same appearance. Root colors that are too hard to read are
  replaced, so no theme can hide work as root.
- `importThemes()` (`themeimport.h`) makes themes from files of other
  terminals and file managers. Each program has a reader that returns the
  same small set of colors, and `makeTheme()` makes all theme colors from
  it. These files come from the web, so the readers must accept anything.
- `ThemeManager` knows the chosen themes (settings `theme/mode`,
  `theme/light`, `theme/dark`), reads the themes folder, and watches it. If a
  file breaks while it is edited, its last good version stays in use.
- When the theme changes, `MainWindow` sets its `QPalette`, which the
  widgets in it inherit but dialogs and menus do not. Parts that need more
  colors connect to `ThemeManager::changed` or read the colors when they
  paint (`themedwidgets.h`). There are no style sheets in the file lists:
  they are slow with many rows.

## Copying, moving, new folders, deleting

F5 copies and F6 moves to the other panel: the marked entries, or the one
under the cursor. A dialog shows the destination (the other panel's
folder), which can be edited: another folder, `user@host:/path`, or a new
name for one entry. A relative path is relative to the source folder.

Shift+F5 copies and Shift+F6 renames the entry under the cursor (not the
marked ones) in the same folder. A dialog asks for the new name: for a copy
`name (2).ext`, for a rename the old name, with the part before a file's
extension selected. It is a normal `copy` job whose destination is the new
name in the same folder; when it is done, the cursor goes to the new name.
A path, `.`, `..`, or the same name is refused.

- Marking: Insert or Space marks the entry under the cursor and moves down;
  Shift+Down and Shift+Up toggle and move. Ctrl+click (Cmd+click on macOS)
  marks one entry, Shift+click a range. Marked names are bold and in
  the theme's color for marks, with a stripe at the edge; the status line
  shows how many and their size. Opening a folder clears the marks.
- The app sends one `copy` request (`CopyJob`), with a connection ID for
  each side (0 for the local disk), so any pair works: local to server,
  server to local, server to server, and on one side. The job retains the
  connections while it runs. A location typed as a panel shows it
  (`user@host:port/path`) uses that panel's connection.
- The core (`core/internal/transfer`, over `core/internal/vfs`) first
  counts what to copy, then copies. `copy_progress` events (at most ten a
  second) carry totals, bytes and files done, and the current file; the
  progress window computes the speed over the last three seconds and the
  time left.
- Each file is written to a hidden temporary file next to the target and
  renamed into place at the end, so a cancelled or failed copy never leaves
  a half-written file, and an overwritten file stays intact until the new
  one is complete. Permissions and modification times are kept (folders
  get theirs after their entries are copied; a file's mode is set through
  the open file); symbolic links are copied as links.
- SFTP cannot give a new file its mode: the server creates it with its
  umask (often 0644) and the mode follows a moment later, when another
  user may already have opened it. If the server's mode allows more than
  the file's own, the core removes the file and writes it in a new folder
  next to it that only the user can enter (0700), then moves it into place.
- On the local disk (macOS and Linux), a copy or delete never follows a
  path again below the folders it starts in (`vfs.Tree`, with Go's
  `os.Root`): it opens each folder from the one above it, checks that it is
  the folder it saw and not a link, and works through the open folder. So
  another user who can change a folder on the way cannot swap it for a link
  and make the job delete or overwrite other files. On Windows, paths are
  used as they are.
- Root panels (see [Root mode](#root-mode-sudo--s-in-the-terminal)) work
  over SFTP, which names every file by its full path. Before a job removes,
  creates, or renames entries in a folder there, the core checks that only
  root and the user can change that folder and every folder (and link)
  above it (`vfs.Guard`). The user's private group counts as the user: on
  Ubuntu, Debian, and Fedora each user has a group of their own, and with
  umask 002 their folders are group-writable. When the root panel opens,
  the core reads `/etc/passwd` and `/etc/group` as root and trusts the
  user's primary group only if it has the user's name, lists nobody else,
  and is nobody else's primary group. It does not see LDAP or NIS, so a
  user or group that is only there is not trusted. Otherwise
  `copy_question` asks (`KIND_UNSAFE`, with who else can change it):
  Continue, Skip (the default), optionally for all such folders, or Cancel.
  Deleting or editing one file in another user's folder needs no question;
  going into a folder of theirs does.
- Files on servers are read with SFTP `WriteTo` and written with
  `ReadFromWithConcurrency`, so many requests are in flight at once.
- A move on one location renames each entry; that fails across disks, and
  an existing folder at the target is merged, so those entries are copied
  and then removed. A source folder is only removed if everything in it
  was moved.
- `copy_question` events ask about an existing file (Overwrite, Overwrite
  if Newer, Skip, Rename, optionally for all remaining files) or a failed
  entry (Retry, Skip, Skip all); answers are `copy_answer` requests. A lost
  connection ends the copy instead of asking.
- `copy_pause` pauses and resumes; cancelling the request stops the copy.
- The progress window's Background button hides it; a button in the status
  bar shows each running copy and brings its window back. Several copies
  can run at once. When a copy ends, panels showing either side reload,
  keeping their cursor, and the keyboard goes back to the panel.
- Names come from the source, which may be a hostile server. Before a name
  becomes part of a path, both file systems check that it is one plain entry
  of a folder (`vfs.FS.CheckName`): not `..`, not a path, and on Windows not a
  device, a name Windows would change, or an 8.3 short name like `GIT~1`
  (Windows finds `.git` by it). Other names are never copied or deleted;
  the user can skip them. Panels leave them out. Dialogs show names and
  server messages as plain text, never as rich text (which could show
  links that open).
- Copying a folder into itself, or a file onto itself, is refused before
  anything is copied.
- A new name in the same folder that differs only in upper and lower case
  (`a.txt` → `A.txt`): on a disk that ignores case (macOS, Windows) the new
  name is the entry itself. The core checks the folder's listing for that
  exact name: if it is missing, a move renames through a temporary name
  (some systems ignore a rename that only changes case) and a copy is
  refused (`same_file`), instead of moving a folder into itself.

### Copies on one server

When both sides of a copy use the same connection (both panels on one
server), the server copies each file itself: the data does not come to this
computer and go back (`core/internal/remote/servercopy.go`). Everything
else works as for any copy (questions, Rename, pausing, the temporary file,
modes and times); only the file data moves another way (`vfs.Copier`):

- With the SFTP extension `copy-data` (OpenSSH 9.0 and newer), on a second
  SFTP channel of the connection, so that the panels' requests do not wait
  behind a long copy. The new file is created with `O_EXCL` and at most its
  final mode (less the server's umask); if the server gives it more (it
  ignored the mode), the copy goes through this computer, which writes the
  file privately. But if setting the mode through the open file changes
  nothing (a file system with fixed modes, such as NTFS or FAT mounted with
  `fmask`), every file there has that mode, the finished copy too, so the
  copy stays on the server. Each request copies up to 32 MiB; the new
  file's size (FSTAT on its handle) tells how much, because servers also
  answer OK when the source ended within the request. Progress, pausing,
  and cancelling happen between requests.
- Otherwise with `dd` in `sh` on the server. `sh` opens the source and the
  new file once (`umask 077`, and `set -C`, so it never opens an existing
  file), and every `dd` (32 MiB) and the final `chmod /dev/fd/3` work
  through those open files: another user who can change the folder cannot
  make the copy write to (or change the mode of) another file by swapping
  the new file for a link. The new file's size, read over SFTP, gives the
  progress. `sh` must see the first file at the path SFTP uses (not so with
  Windows servers). If the mode cannot be set through the open file, the
  copy goes through this computer.
- If neither works (an SFTP-only account, no `sh`, no free session on the
  connection), or the channel or shell ends while the connection still
  works, the copy goes on through this computer.
- `copy_progress` has `on_server` set once a file is copied this way; the
  progress window and the status bar button say "on the server".
- Root panels have only their one SFTP channel, so their copies go through
  this computer.

### Direct copies between servers

Normally a copy between two servers passes through this computer: the core
reads from one over SFTP and writes to the other (in memory; nothing is
stored locally). When both sides are different servers, the copy dialog
offers "Copy directly between the servers" (remembered for next time).
Then `copy` has `direct` set and the core (`core/internal/remote/direct.go`)
runs the copy on the source server:

- rsync if the source server has rsync 3.1 or newer (for
  `--info=progress2`) and the destination has rsync; otherwise scp (over
  SFTP with OpenSSH 8.7 or newer; with the older protocol the path is quoted
  for the destination's shell).
- The command runs in the user's login shell on the source server. Its
  words are quoted so that POSIX shells and fish read them the same way
  (`terminal.ShellQuote`: a quote or a backslash goes outside the single
  quotes, because fish also reads `\\` and `\'` inside them). With another
  login shell (tcsh, nushell, ...), or with the old scp protocol and such a
  shell on the destination, the copy stops with `direct_failed`.
  `copy_progress` says which (`method`), and the progress window's title
  and status bar button show it; copies through this computer show
  "SFTP" (and "through this computer" between two servers).
- The source server logs in to the destination with the local SSH agent,
  forwarded for this command only (the copy fails with an explanation if
  there is no agent). sshd keeps the agent socket until the connection
  ends, so without `ForwardAgent` the core refuses the server's agent
  connections at other times, and closes those opened during the copy when
  it ends. It checks the destination's host key against the key
  DirHatch verified: a temporary `known_hosts` file under
  `~/.cache/dirhatch/direct-*` on the source server, removed afterwards;
  the server's own `~/.ssh` is not touched. `BatchMode=yes`: it never asks
  for a password.
- The command runs in a pseudo-terminal, so cancelling hangs it up (rsync
  removes its temporary file; scp may leave a partial file). DirHatch
  reads rsync's `progress2` and file names, or scp's progress meter.
- Existing entries are asked about once, before starting: Overwrite,
  Overwrite if Newer (`--update`), Skip Existing (`--ignore-existing`);
  with scp only Overwrite. There is no Rename and no pausing.
- A move uses `--remove-source-files` and then removes the empty source
  folders (scp: removed over SFTP after the copy succeeded).
- If it cannot run (a jump host in front of the destination, no rsync or
  scp, the destination refuses the login, it cannot be reached), the copy
  stops with code `direct_failed` and a message saying why; it does not
  quietly copy through this computer instead.

### New folders and deleting

- F7 asks for a name and sends `make_dir` with the full path; `a/b/c`
  creates the missing parents. An existing name is an error ("exists").
  The cursor moves to the new folder (the first one of `a/b/c`).
- F8 asks first (Enter deletes, Esc cancels; the box is Qt's own, because
  the native macOS alert never gives Enter to a destructive button), then:
  - Local entries go to the Trash (Recycle Bin on Windows). The app does
    this itself with `QFile::moveToTrash`, which uses each system's own
    trash (on macOS, Finder's Put Back works); the core has no portable
    way to do it. It runs on a worker thread so a slow disk cannot freeze
    the window.
  - Shift+F8, anything on a server (servers have no trash), and anything
    in a root panel on this computer (root's files do not belong in the
    user's Trash) deletes for good with a `delete_files` request. It works like a copy: counting
    first, `copy_progress` events, the progress window, Retry/Skip/Skip
    all for entries that fail, pausing, and cancelling. Links are removed,
    not followed; a folder stays if something in it could not be deleted.

## Properties (Cmd+I, Alt+Enter)

`PropertiesDialog` shows the size, owner, and permissions of the marked
entries, or the one under the cursor (on `..`: the panel's folder), and
changes them. It works the same for local files, files on a server, and root
panels. Local files on Windows have no Unix owner or permissions: there it
shows only the name, type, size, and time.

- `properties` reads the entries. For several, the answer has the permission
  bits that all of them have and those that any has, so the dialog can show
  "some of them" and change only the bits the user clicks. It also says what
  the user may change: the permissions and group as the owner or root, the
  user only as root.
- Names of users and groups come from the system on this computer (also in
  its root panels, because macOS does not list users in `/etc/passwd`), and
  from the server's `/etc/passwd` and `/etc/group` over SFTP. Others (LDAP)
  show as numbers. If the server does not list the user there, the core
  cannot tell who owns what, and lets the user try.
- `measure` counts what is in the folders while the dialog is open, without
  following links; closing the dialog cancels it.
- `change_attributes` is a job like a delete (`CopyJob`, `transfer.Change`):
  progress, pausing, Retry/Skip, and cancelling. The progress window opens
  only after half a second. For each entry:
  - The owner changes before the mode, because a new owner clears setuid and
    setgid. They stay cleared unless the user sets them again (a user's setuid
    program must not become root's by accident); the dialog says so. A folder
    comes after what is in it, unless its new mode is what lets us read it.
  - Links are never followed. Their permissions stay; their owner changes on
    this computer, but not on servers, where SFTP would change the file they
    point to.
  - "Execute only for folders and programs" is `X` in `chmod`.
  - The core reads the first changed entry of each folder again: FAT and
    some servers say that it worked and change nothing.
- SFTP follows a link that somebody puts in the place of an entry. So the
  core looks at each entry again just before it changes or enters it. In a
  root panel, and on a server signed in as root, it also checks who can
  replace entries in each folder (`Guard.CheckEntry`), and asks
  (`KIND_UNSAFE`), also for a single file. In a sticky folder like `/tmp`
  that includes the entry's new owner.

## Viewer and editor (F3, F4)

F3 views and F4 edits the file under the cursor, with Scintilla (the editing
component) and Lexilla (its syntax-color lexers), both in `third_party/`. The
view (`EditorView`) covers the panels; Esc or F10 closes it. It works the
same for local files, files on a server, and root panels.

- Shift+F4 asks for a file name in the panel's folder and edits it. If the
  file does not exist (`file_read` fails with `not_found`), the editor
  starts empty in UTF-8, and nothing is written until the first save
  (F2 saves an empty file). That save sends `file_write` with `create`:
  the core creates the file exclusively (0644, less with the umask) and
  fails with `exists` if something is there, also a link; the app then
  asks before saving with `overwrite`.
- This is the only place where file contents pass through the app. The
  core reads and writes the file; the app never opens it itself.
- `file_read` (connection, folder, name; the core joins them): the core
  sends `file_read_started` (absolute path with links followed, size,
  time, encoding, BOM, binary, file ID), then the text as UTF-8 in
  `file_read_page` events of 1 MiB. The header shows that path.
  Files over 64 MiB fail with `too_big`; the text must fit in memory.
- Encoding: a BOM (UTF-8, UTF-16 LE/BE) wins, then valid UTF-8, then
  windows-1252. The user can read the file again with another encoding
  (a WHATWG label, converted with `golang.org/x/text`). UTF-8 bytes pass
  through unchanged, so invalid bytes survive a save.
- A file with NUL bytes in its first 64 KiB is binary: the viewer shows it
  as it is, the editor asks first (`binary` error without `allow_binary`).
- `file_write` saves: the core asks for the text with `file_write_need`
  events, and the app answers each with one `file_write_data` request of
  up to 4 MiB, so a big save does not block other messages. The core
  converts the text to the file's encoding (`unsupported_character` if it
  cannot; the app then offers UTF-8) and adds the BOM again.
- Save is safe, like Vim's `backupcopy=auto`: the core writes a temporary
  file in the same folder and renames it over the file. It writes in place
  instead when it cannot create files in the folder, or when a new file
  would get another owner or group or break hard links; then it opens the
  file without emptying it, checks that it is the file it checked (not a
  link put there meanwhile), and empties it through the open file. The
  file mode is kept.
- The save goes to the path that `file_read_started` reported and does not
  follow a link there: another user who can change the folder could have
  put one in place of the file.
- Changed on disk: `file_write` carries the size, time, and file ID (owner
  and group; on macOS and Linux also device and inode) the file had when
  read (or last saved). If they differ, the file is gone, or it is a link
  now, the save fails with `changed`, and the app asks before saving with
  `overwrite` (which replaces a link with the file).
- In a root panel, a folder that other users can change fails with
  `unsafe_folder` (as for copies, see above); the app asks, and saves
  with `allow_unsafe_folder`.
- Line endings and tabs or spaces are taken from the start of the file and
  kept for new lines. Syntax colors are chosen from the file name, or from
  a `#!` line, and are off above 16 MiB.

## Servers (SSH and SFTP)

A panel can show a folder on a server. The core connects with a pure-Go SSH
client (`core/internal/remote`) and reads folders over SFTP.

- Settings come from the user's `~/.ssh/config` (with `Include`): `HostName`,
  `User`, `Port`, `IdentityFile`, `IdentitiesOnly`, `IdentityAgent`,
  `ProxyJump`, `ForwardAgent`, known hosts files, `StrictHostKeyChecking`,
  `HashKnownHosts`, `ConnectTimeout`, and `ServerAliveInterval`. `ProxyCommand` is not
  supported yet.
- Login order: keys (SSH agent first, then key files), keyboard-interactive,
  password. A key with a passphrase is only unlocked when the server accepts
  it, so the user is not asked for keys that do not matter.
- Host keys are checked against `known_hosts`, like OpenSSH. A new key is
  shown to the user (or accepted, depending on `StrictHostKeyChecking`) and
  added to `known_hosts`. A revoked key always stops the connection. A
  changed key also stops it, but the user is asked whether to replace the
  key (for a reinstalled server): "Replace Key" removes the old keys of the
  host from the user's `known_hosts`, like `ssh-keygen -R` (the old file is
  kept as `known_hosts.old`), and trusts the new key. There is no such
  question with `StrictHostKeyChecking yes`, or when an old key is in the
  global `known_hosts` or is a `@cert-authority` line.
- `connect` runs until the connection is open. When the core needs a
  password, a passphrase, or a decision about a new or changed host key, it
  sends a `connect_prompt` event, and the app answers with `connect_answer`. Answers
  are never logged or stored. The response is a connection ID that
  `list_dir` uses; 0 means the local disk.
- Keepalives detect a dead connection; listing then fails with
  `connection_lost`, and reloading the panel reconnects.
- In the app, `ConnectionManager` shares one connection per server between
  the panels and closes it when no panel uses it. `DirectoryModel` holds a
  destination (empty for the local disk) and switches to a server only once
  the folder there has opened.
- The terminal follows the active panel to the server too (see
  [Terminal on a server](#terminal-on-a-server)).

`core/cmd/dirhatch-test-sshd` is a small SSH and SFTP server used only by
tests, so they run without a real `sshd`.

## Terminal

```
TerminalWidget ── keys, paste ──► TerminalScreen ── bytes ──► TerminalSession ──► core
 (draws cells)  ◄── changed ───── (libvterm)     ◄── output ─                   ◄──  PTY / ConPTY
```

- The core runs the user's shell in a pseudo-terminal (`core/internal/terminal`,
  PTY on macOS and Linux, ConPTY on Windows). On macOS it is a login shell, so
  `PATH` is set up even when the app starts from Finder. The shell gets
  `TERM=xterm-256color`.
- XON/XOFF flow control is off in DirHatch's terminals, local and on servers
  (the SSH terminal request asks for `IXON 0`). Otherwise Ctrl+S stops all
  output until Ctrl+Q, which looks like a frozen terminal and stops panel
  sync. Ctrl+S reaches the shell instead (forward history search in bash).
- `terminal_open` runs as long as the shell: output arrives as
  `terminal_output` events, and the response says how the shell exited.
  Cancelling the request closes the terminal. `terminal_input` and
  `terminal_resize` refer to it by the open request's ID. The core handles
  them in the order they arrive, so typed text is never reordered.
- `TerminalScreen` wraps [libvterm](third_party/libvterm): it turns output
  into cells and keeps up to 10,000 lines of scrollback. It also turns keys
  and pasted text into bytes, including bracketed paste.
- `TerminalWidget` draws the cells with the theme's colors and a monospace
  font, and handles selection, copy and paste, and scrolling.
- The app handles core messages for at most about 8 ms at a time before it
  lets the window paint and react, so a flood of output cannot freeze it.

`apps/desktop/tests/bench_terminal` measures `cat` of a 100 MB file and how
fast Ctrl+C stops endless output (macOS and Linux).

### Panel sync

The active file panel (the one used last) follows `cd` in the terminal, and
the terminal follows the active panel, also when you switch panels.

- The core starts zsh and bash with small hook scripts
  (`core/internal/terminal/shellintegration`). It never changes the user's
  own startup files:
  - zsh: `ZDOTDIR` points to DirHatch's folder, whose files load the user's
    `.zshenv`, `.zprofile`, and `.zshrc`, add the hooks, and then give
    `ZDOTDIR` back.
  - bash: `--init-file` points to a script that loads the files bash would
    load itself (login or not), then adds the hooks.
  The scripts are written to the user's cache folder, in a subfolder named
  after their content. Without a cache folder of the user's own there are
  no hooks: a shared folder like `/tmp` could hold another user's scripts.
- Before each prompt the hooks send the current folder (OSC 7,
  `file://host/path`) and mark where the prompt starts and ends (OSC 133 A and
  B). These codes are invisible. `TerminalScreen` turns them into signals.
- Any program or server can print these codes. So the core gives each
  terminal a random token (`DIRHATCH_TOKEN`, and `token` in
  `terminal_started`), and the hooks add `token=<token>` to their prompt
  marks. `TerminalSession` ignores marks without it: it never types into
  the terminal because of them (a `cat` of a file, or `ssh` to another
  host, could print them). Marks of other shells (fish, PowerShell profiles)
  are ignored for the same reason.
- Terminal → panel: a folder reported from this computer opens in the active
  panel. A different host name (for example after `ssh` in the terminal) is
  ignored.
- Panel → terminal: when the active panel opens another folder, or the other
  panel becomes active (Tab or a click), and the shell
  waits at an empty prompt (after a prompt end mark, before the user typed
  anything), `TerminalSession` changes the shell's folder. While a command
  runs, nothing is sent. While the shell is still starting, it changes to
  the panel's folder at its first prompt, and the folder it started in is
  not sent to the panel: the panel moved on since (for example in a new
  tab, opened while a slow shell starts).
  - zsh: the hook announces `dirhatch=zle` in its prompt start mark. DirHatch
    then sends a hidden key (`ESC [5001~`, the folder percent-encoded, BEL).
    A zsh widget changes the folder and redraws the prompt; no command
    appears and the history is unchanged.
  - bash cannot redraw its prompt from a key binding, so DirHatch types
    ` cd -- '<folder>'` (the leading space keeps it out of the history) and,
    when the next prompt starts, erases the old prompt and the command from
    the screen. A folder name is typed only as printable ASCII, with
    everything else as escapes in `$'...'` (`shellquote.h`), because a control
    character in a name would work as a key. The hooks also turn off
    readline's `convert-meta`: with it, some versions of bash (3.2 on macOS)
    take non-ASCII letters for Alt+key in locales without UTF-8.
- Pasted text loses its control characters, except tabs and line ends.
- `sudo -s`, `sudo -i`, `sudo su`, and `su` keep the hooks: see
  [Root mode](#root-mode-sudo--s-in-the-terminal). Any other shell started
  inside the terminal (for example `bash` or `sudo bash`) has no hooks. The
  status bar then says sync is waiting for the prompt and offers to load the
  hooks into that shell with one command.
- Other shells (fish, PowerShell, cmd) work without sync for now. The
  panel follows their own OSC 7, but DirHatch does not type into them.

### Root mode (`sudo -s` in the terminal)

After `sudo -s` the terminal and the panels of that location (this computer
or one server) work as root, and go back on `exit`. The user types the
password only in the terminal; DirHatch never sees it.

- Before each prompt the hooks put their `bin/` folder first in `PATH`. It
  has small `sudo` and `su` programs (`wrap.sh`). A program, not a shell
  function: users often have their own `sudo` function or alias, and those
  run `command sudo`, which skips functions but searches `PATH`. The program
  removes its folder from `PATH` (so the real program, and the root shell,
  never find it again), runs only on a terminal, and asks `switch.sh`: for
  `sudo -s`, `sudo -i` (with `-u`, `-g`, `-H`, `-E`, `-k`, `-n`, also joined
  like `-iu root`), `sudo su [-] [user]`, and `su [-] [user]` with nothing
  after them, it runs the real command with `/bin/sh -c CODE` added;
  anything else runs the real program unchanged. `/usr/bin/sudo` and
  `DIRHATCH_SUDO_HOOKS=0` skip it.
- With `-s` and `-i`, sudo backslash-escapes the command for the shell's
  `-c` but leaves `$` alone, and a newline becomes a line continuation. So
  CODE is one line without `$`: `` exec /bin/sh -c "`printf '<DATA>'`" ``.
  DATA is the boot script (`boot.sh` with the hook files after it) with
  `%` doubled, newlines as `\n`, and every quote, `$`, backslash, and
  backquote as an octal escape. For `su`, which gives the command to the
  target's shell as is, `switch.sh` escapes it the way sudo does.
- sudo keeps its command line while the root shell runs, and `ps` shows it
  to every user. So when the target is root and the hooks folder is on a
  local disk, DATA is short (about 700 bytes): `switch.sh` writes the boot
  script once to `bundle.sh` in the hooks folder, and DATA reads that file
  into memory, checks its SHA-256 (given in DATA), and runs that same text.
  If the check fails, the shell starts without hooks and says why. For
  other targets (they often cannot read the user's home) and on Linux
  network file systems (NFS may map root to nobody), DATA is the whole boot
  script (about 30 KB).
- `su` adapters: util-linux gets `--session-command` (plain `-c` starts a
  new session without a terminal: no job control, no Ctrl+C), BusyBox
  `-c`, macOS and BSD the user name (`root` if none was typed) and then
  `-c` for the target's shell. Unknown `su` programs run unchanged.
- sudo does not pass `DIRHATCH_TOKEN` on, and its command line is public.
  So for root on a local disk, `switch.sh` writes the token to
  `.token-<checksum>` in the hooks folder (mode 0600: only the user and
  root can read it) and puts only its path in DATA (`DH_TOKEN_FILE`); the
  boot script reads and removes it. Other users cannot read the file: their
  shells (`sudo -u postgres -s`) have no token, so DirHatch does not type
  into them, but the panel still follows their folder.
- The boot script runs as the new user. It writes the hook files into a new
  private folder (`mktemp -d`) and starts the shell with them: the invoking
  user's `$SHELL` for `sudo -s` (taken before sudo runs, because
  `env_reset` changes it), the target's shell otherwise. It is never a login
  shell: after `sudo -i` and `su -` the shell that ran the boot script
  already read the profile files. The folder is removed when the shell exits
  (`zshexit`, or a bash `EXIT` trap if the user has none).
- Before each prompt the hooks also send OSC 6973 `user;<uid>;<name>;<pid>`.
  `TerminalSession` keeps a stack of shells by pid: a new pid is a shell
  inside the previous one; a prompt from an outer pid means the inner ones
  have exited. The status bar shows the terminal's user when it is not the
  one DirHatch started (red for root).
- A root shell that the boot script started from a non-root shell runs
  `lend.sh` once, at its first prompt:
  - It picks an SFTP server that root owns, with every folder above it, and
    that only root can change: the system `sftp-server`
    (`/usr/libexec/sftp-server` on macOS, the OpenSSH paths on Linux), or on
    this computer the DirHatch core (`dirhatch-core sftp-server`, the
    `github.com/pkg/sftp` server) if a package installed it there.
    Otherwise it sends OSC 6973 `lend-failed;no-sftp-server` and the panels
    stay as the user.
  - It makes `/tmp/dirhatch-lend.XXXXXXXX` (root's, mode 0711) with two named
    pipes `in` and `out` that belong to the base user (mode 0600): nobody
    else can open them, and nobody but root can swap them.
  - A root supervisor, in the background without a terminal, starts the
    server on the pipes. The server removes the folder once both pipes are
    open and checks a random token in the first line before it runs
    `sftp-server`. The supervisor stops the server about a second after the
    root shell exits, or after 10 seconds if the pipes were never opened
    (it stops the waiting server first, then removes the folder).
  - It sends OSC 6973 `lend;<folder>;<token>`.
- Anything printed in a terminal can send OSC codes. `TerminalSession`
  accepts a lend only from a root shell inside a non-root one, and the core
  checks before it opens anything (`lend_open`): the folder is a real
  folder, root's, mode 0711; the pipes are named pipes of the base user,
  mode 0600 (on this computer, the core's own uid). Only root can make such
  a folder, so printed text cannot fake a root panel (`lend_refused`).
- The core opens both pipes at once: on this computer itself, on a server
  with `cat` over the panel's SSH connection. It writes the token, then
  speaks SFTP. The lend is a connection with the request's ID that has SFTP
  only: no terminal and no direct copies. It ends when the server stops,
  when the SSH connection ends, or with `disconnect`.
- `ConnectionManager::setLend()` makes the lend the connection of its
  location: panels there read through it (a red `root` badge in the path
  bar), and copies and deletes that start there use it. When the lend ends,
  the panels read their folder again as the user, or go to the home folder
  if the user cannot read it.
- A shell as another user (`sudo -u postgres -s`, `su postgres`) keeps the
  hooks, and the panel follows its folder. It has the terminal's token only
  if the environment was passed on (`su` without `-`), so DirHatch may not
  type into it. The panels stay as the base user: a non-root user cannot
  give its pipes to the base user.

### Terminal on a server

There is one terminal area. It shows the shell for the active panel's
location: the local shell, or a shell on the server the panel shows. Each
location has its own shell, started the first time a panel goes there; it
keeps running in the background while the other location is shown.

- `terminal_open` with a `connection_id` opens the shell over the panel's
  SSH connection, which the terminal also holds, so closing the panels does
  not drop the shell.
- The core asks the server for the user's login shell (`$SHELL`), which
  reads every command the core sends. For zsh and bash it uploads the same
  hook scripts over SFTP to `~/.cache/dirhatch/shell-integration/<content
  hash>` on the server (once per version) and starts the shell with them
  and the terminal's token (`DIRHATCH_TOKEN=... exec ...`: other users can
  see it with `ps` only until the shell starts). fish starts in the panel's
  folder too, without sync. Other shells (tcsh, nushell, ...), or a server
  that does not say, start as plain login shells: DirHatch does not know
  how they read quotes.
- Panel sync works as on the local disk, between the panel and the shell of
  the same location. Folder reports are only accepted from the server the
  shell started on; an `ssh` to another host inside the terminal is ignored.
- When the connection drops, the terminal says so; Enter reconnects and
  starts a new shell.
- `exit` in a server's shell takes the active panel back to the local disk;
  the next visit starts a new shell.
- With `ForwardAgent` on, programs in the shell can use the local SSH agent:
  each agent connection the server opens gets its own connection to the
  local agent, as with OpenSSH. OpenSSH's sshd accepts the forwarding
  request only once per connection and gives every later session
  `SSH_AUTH_SOCK` by itself, so DirHatch asks only once per connection
  (the test server behaves the same way). Without `ForwardAgent`, after a
  direct copy, that socket exists but the core refuses its connections.
- If `~/.ssh/config` says nothing about `ForwardAgent` for a server (no
  matching `Host` block sets it, `Host *` included) and a local agent is
  running, the core asks after logging in (`KIND_FORWARD_AGENT`). The
  dialog's default is not to forward. "Remember for this server" (on by
  default) keeps the answer in DirHatch's settings, never in `~/.ssh/config`;
  it is sent with later `connect` requests. Panel > Forget SSH Agent
  Forwarding Answers clears them. The config always wins over a remembered
  answer.
- `ssh` in the local terminal: a plain `ssh host` (also with `-p port`,
  `-l user`, or `ssh://user@host:port`) does not run ssh. The hooks define an
  `ssh` function (only in DirHatch's local shells, marked by `DIRHATCH_SSH`,
  and only if `ssh` is not a function already) that sends OSC 6973
  `ssh;<token>;<destination>` instead. The token is random for each shell
  (the value of `DIRHATCH_SSH`), so text printed in the terminal cannot make
  DirHatch connect to a server. The active panel opens the server, and the
  terminal shows DirHatch's shell there, so the panel, the terminal, and
  panel sync share one connection. Anything else (port forwarding, a jump
  host on the command line, a remote command, input that is not a terminal)
  runs the real ssh, as does `command ssh`.

## Update check

DirHatch tells about a new version; the user downloads and installs it. It
cannot install updates itself while its packages are not signed.

- The core (`core/internal/update`) reads the list of releases from GitHub's
  public API, all pages of it. Drafts are not in that list, so publishing a
  release on GitHub is all it takes to tell users. A pre-release version
  hears of every newer version, a stable one only of stable ones.
- GitHub sees the IP address and the DirHatch version (`User-Agent`), and
  nothing else. The link to the release is made from its tag, not taken from
  the answer.
- The app (`UpdateChecker`, one for all windows) asks 10 seconds after the
  start and then once an hour whether a day has passed since the last check
  that worked. A failed automatic check shows no message. Only one check runs
  at a time: if the user asks during an automatic one, its answer is shown as
  the answer to the user.
- `UpdateDialog` shows the release notes and opens the release's page in the
  browser. If the check was automatic, the dialog does not take the keyboard,
  and it does not open over a question. The status bar shows the version
  until the user skips it or DirHatch quits.
- Help menu: Check for Updates, and Check for Updates Automatically (setting
  `updates/automatic`, on by default). Skip This Version is
  `updates/skipped`; Check for Updates still shows that version.
- The core takes a proxy only from the environment (`HTTPS_PROXY`), not from
  the system's settings.

## Repository layout

| Path | Contents |
|---|---|
| `apps/desktop/` | Qt Widgets desktop app (C++) and its tests |
| `core/` | Go core; the program is `core/cmd/dirhatch-core` |
| `core/internal/accounts/` | Names of users and groups |
| `core/internal/localfs/` | Reading folders on the local disk |
| `core/internal/terminal/` | Running a shell in a pseudo-terminal, and the shell hooks (`shellintegration/`, also for sudo and su) |
| `core/internal/remote/` | SSH connections, SFTP folders, copies on one server, and root shells' lends |
| `core/internal/vfs/` | File operations on the local disk or a server, behind one interface |
| `core/internal/transfer/` | Copying and moving between any two locations, deleting, and changing permissions and owners |
| `core/internal/textfile/` | Reading and saving files for the viewer and editor, with encodings |
| `core/internal/update/` | Looking for a newer version on GitHub |
| `core/internal/testsshd/` | Test SSH server (not shipped) |
| `third_party/` | Copies of small libraries with their licenses (libvterm, Scintilla, Lexilla) |
| `proto/` | Protobuf schemas shared by C++ and Go |
| `scripts/` | Helper scripts used by CI |
| `packaging/` | Scripts and files that build the installers for each system (also used by CI) |
| `version.txt` | Product version, the only place it is stored |

## Build

CMake is the single entry point. It builds the C++ app and runs `go build`
for the core, placing `dirhatch-core` next to the app executable (inside the
app bundle on macOS). Both get the product version and the same build ID.

The Go code can be built and tested without Qt: `go test ./...`.

Generated Go code from `proto/` is committed (run `buf generate` after
changing a schema). C++ code is generated during the CMake build.
