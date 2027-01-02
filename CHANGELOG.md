# Changelog

## Unreleased

- The right-click menus follow Dolphin's: the same order, an icon on every entry, **Open in Split View**,
  **Create New** also on a folder (it creates inside that folder), and check boxes for entries with two states
  (**Hide**, **Hide Section**, **Show All Entries** in Places).
- Renaming: a click anywhere outside the name field saves the new name, like in Dolphin.
- The zoom level is kept per view mode: Icons, Compact and Details each have their own, also in a folder's own
  view (`.directory`).
- Details view: the pointer turns into the column-resize arrow at a column's edge.
- Configure Beluga: searching also hides the settings that don't match inside the pages, not only the pages.
- Configure Beluga → Context Menu: the basic entries can be switched off too (**Create New**, **Open With**, **Cut**,
  **Copy**, **Paste**, **Rename…**, **Move to Trash**, **Disk Usage**, **Show Hidden Files**,
  **Remember View for This Folder**, **Properties**).
- Your own context menu actions: the icon can be an image file or picked in the icon chooser, **Browse…** picks a
  script as the command, an action can be shown on the empty area of a folder (it gets the folder), and the arrow
  buttons change the order.
- Folder previews: with previews on, a folder's icon shows up to four previews of the files inside it, drawn on
  the folder icon of your icon theme. It works for every local folder. Switch it off with **Folders** under
  **Configure Beluga › Previews**.

## 1.5.0

- Fixed: the file chooser showed no files for most filters of other programs. GTK and Chromium programs send
  patterns such as `*.[gG][iI][fF]`, which weren't understood; `*/*` and files of unknown type now match too.
- Fixed: pixels of letters that reach below the line (g, j, p, q, y) stayed on screen after a file was gone, or
  were missing in a name that had just appeared. GTK repaints only the parts of a window it thinks changed and
  misses a row of text pixels with hinted fonts; Beluga's windows are now repainted whole.
- Fixed: deleting thousands of selected files froze the window (and the progress throbber) for seconds at a time
  while the folder was open. Files that go away together now leave the view in one step.
- Batch rename (<kbd>F2</kbd> with several items selected) has more options, with a live preview of the old and
  new names: a name template (`[N]` old name, `[E]` extension, `#`/`[C]` number, `[D]` date), numbering with start,
  step and digits, find and replace (also ignoring case or as a regular expression), removing and inserting
  characters at a position, and lower/UPPER/Title case for the name, the extension or both. Names that clash are
  marked and can't be applied; names can be swapped; the whole rename is one undo step.
- Phones and cameras get a path that stays the same: `/run/user/1000/beluga/<Name>` is a link to the folder gvfs
  mounts the device at, whatever that is called this time. The name is remembered per device in
  `~/.config/beluga/devices.conf`. The location bar shows this path and understands it. Hiding a phone in Places
  now also holds when it reconnects (a phone hidden before has to be hidden once more).
- New settings under **Configure Beluga → Interface → Devices** (off by default): mount removable devices when
  they are plugged in, also phones and cameras, and show the device in a new tab.
- Fixed: a GTK warning ("Trying to measure GtkGrid … for height …") each time Configure Beluga opened.
- **Adjust View Display Style… → apply to subfolders** looks for the subfolders in the background instead of
  blocking the window.
- Fixed: clicking **Network** froze the window for seconds while gvfs started its network browsing. The window no
  longer waits for gvfs or the disk in several places: the Disk Usage button, the trash state, the free space of
  devices in Places, folder names of remote paths in the location bar, a remote root in the Folders panel, and the
  Information panel (a large selection is counted from what the view already knows).
- Tool bar icons of KDE-style icon themes (Breeze, Tela, Papirus) are drawn in the theme's text colour, as in
  Dolphin. GTK showed them in the icon file's fixed grey, so Back, Forward and Up looked disabled on dark themes.
- `--log=3` reports when Beluga's window was blocked ("stall: main loop blocked 820 ms") and where.

## 1.4.4

- Devices: phones, cameras and players (MTP, PTP, iOS) and audio CDs show under Devices and open like a USB drive.
  The path starts with the device's name and the editable location shows a folder, not an `mtp://` address.
- Devices: encrypted (LUKS) volumes are listed with a padlock; clicking one asks for the passphrase, and unmounting
  locks it again.
- Devices: network and FUSE mounts (NFS, CIFS, sshfs, rclone) are listed. Without UDisks2, or when it starts later,
  the list no longer stays empty.
- Devices: Safely Remove unmounts every volume of the drive, then ejects and powers it off. A device can be hidden
  from its context menu. With **Show full path inside location bar** off, the path of a drive starts with its name.
- New Tab opens the start location (Home) instead of a copy of the current folder. **Configure Beluga › Interface ›
  Folders & Tabs › New Tab** switches back to the current folder. Duplicate Tab still copies a tab.
- Fixed a crash while quitting: the process ended under a background thread that was still indexing or measuring
  folders.
- Paste: text or a picture on the clipboard is pasted as a new file, after asking for its name.
- The self-test brings its own devices (a private D-Bus daemon with a stand-in for UDisks2 and a stand-in phone).

## 1.4.3

- Icons view: items keep at least 12 px between them (6 px with compact spacing) and 8 px (4 px) between rows,
  so a full folder still has empty space to right-click for the folder menu or to start a selection rectangle.

## 1.4.2

- Switching tabs showed the location bar, title and panels of the tab just left.

## 1.4.1

- Fixed: opening a folder in the file chooser (double-click or Enter) could open a garbled location and show an
  empty folder: the folder's address was read after the list holding it had been cleared.
- Fixed: the arrows of the Details tree didn't turn when a folder was opened or closed.

## 1.4.0

- Added: `--log[=1|2|3]` writes a log to the terminal for bug reports: 1 errors, 2 also actions (folders opened,
  file operations, searches, mounts, portal and D-Bus requests, programs started), 3 also details (timings, item
  counts, every file of a copy). `--log-file=FILE` writes it to a file too, with GLib's and GTK's warnings. A
  logging Beluga runs on its own. `BELUGA_LOG` and `BELUGA_LOG_FILE` do the same for a Beluga started by D-Bus.
- Added: shell completions for bash, zsh and fish (installed to `share/bash-completion/completions`,
  `share/zsh/site-functions` and `share/fish/vendor_completions.d`).
- Added: **Rename…** (<kbd>F2</kbd>) and **Remove** in the context menu of a server in Network: rename edits its Places
  entry (name, address, icon), Remove takes it out of Places.
- Fixed: Network didn't update when a server was added to or removed from Places.

## 1.3.1

- Fixed: the location bar showed remote folders as gvfs's mount folder (`/run/user/1000/gvfs/ftp:host=…`) instead
  of their address (`ftp://user@host:2121/`).
- Fixed: FTP folders filled the terminal with GLib warnings (`GFileInfo created without standard::is-backup`).
- Changed: Network lists the servers in Places, so locations added with **Add Network Location** show there. Network
  is read only: its entries can't be renamed, deleted, cut or dragged, and it has no Disk Usage column.

## 1.3.0

- Added: **Add Network Location…** in the context menu of Network (`network:///`), in place of Create New. Like
  FileZilla's Site Manager: protocol (SFTP, FTP, FTP over TLS, SMB, WebDAV), host, port, logon type (Anonymous,
  Normal with a password, Ask for password, Key file for SFTP), user, folder and name. An address typed or pasted
  into **Address** fills in the fields. With Normal, Beluga connects at once and the password is kept in the keyring;
  a key file is added to `~/.ssh/config` as a `Host` alias, because gvfs connects through ssh's settings. The
  location is added to Places and opened. Nothing can be created or pasted inside Network any more.
- Fixed: the file chooser's tool bar showed as a white strip with some themes (pywal); it now looks like the main
  window's. The empty part of usage bars (Disk Usage column, devices in Places) is no longer white.

## 1.2.0

- Changed: a folder's own view (**View → Remember View for This Folder**, **Adjust View Display Style…**, or every
  folder when each remembers its own style) is saved in the `[Beluga]` group of the folder's `.directory` file, so
  it stays with the folder when it is moved, copied or synced. Views remembered before are moved there the next
  time the folder is opened. Folders where `.directory` can't be written (read only, remote, inside archives) keep
  theirs in `~/.local/share/beluga/viewprops.conf`. "All folders" makes views saved before it stop counting.
- Translations: all 63 languages are now complete (806 of 806 messages). 50 languages had only 24–46% before, and
  the 13 complete ones lacked the "weekday at time" date format.

## 1.1.1

- Fixed: work finished in the background (search results, file operations) could be handed back on the background
  thread instead of the main one, which sometimes left a search hanging. 1.1.0 was tagged but never released
  because of this; its changes are below.

## 1.1.0

- Added: folder icons. Click the icon in a folder's Properties to pick one of the theme's icons or an image; it is
  saved in the folder's `.directory` file, as Dolphin does, and Beluga shows the icons such files set. The Places
  panel's Edit dialog has the same icon chooser.
- Added: a Details tab in Properties for audio, video and image files (what the Information panel shows).
- Added: **Configure Sections…** in the Places panel's context menu: show hidden sections again and change their
  order.
- Added: Configure Beluga → Trash → Keep the trash on the home drive: files from other drives are copied into the
  home trash, so those drives get no `.Trash-1000` folder.
- Added: the location bar shows a drive icon at every mount point in the path.
- Changed: New Tab sits right after the last tab; a split tab's name shows the active side in bold; Open With menus
  show the programs' icons; Configure Toolbars marks actions that aren't in their default place with `*`, and
  double-clicking a row only selects it.
- Changed: the filter bar and the selection check boxes on items are off by default (as in Dolphin).
- Changed: cut items look different from hidden ones (fainter, in italics); the dividers between panels and views
  show in dark themes.
- Fixed: a crash when a window closed while a setting changed.
- Fixed: context and tool bar menus were about 30 px too short, so their last rows scrolled although the menu
  fitted on screen.
- Fixed: the long date format had two spaces before single-digit days ("Created:" in Properties); the Open With row
  in Properties is aligned and shows the program's icon.
- Fixed: text fields no longer beep (Backspace in an empty search field, also in Configure Beluga).
- Fixed: network locations without gvfs now say that gvfs is needed instead of "Operation not supported".
- Fixed: GTK's frame timing warnings no longer fill the terminal.

## 1.0.0

The first stable release. Beluga is now laid out like Dolphin and adds a Vim mode, a configurable tool bar, Disk
Usage, archives as folders, a file chooser for other programs and an instant name index.

- Added: **Vim mode** (off by default; Configure Beluga → Vim Mode). Normal mode: h j k l and the arrows move, counts
  (5j), gg / G, Enter opens, - goes up, H / L back and forward. v selects every item the cursor passes, V a range
  like Shift, Ctrl+V a block of the grid. y copies, d cuts, dd moves to the trash, D deletes, p pastes, i / a / cw
  rename (insert mode), o / O create a folder / file, u / Ctrl+R undo and redo, gt / gT switch tabs, qq closes a tab,
  the leader key (Space) starts more (<leader>t new tab, <leader>s split, <leader>h hidden files …). : opens a
  command line: :q, :q!, :qa, :e PATH, :tabnew, :sp, :mkdir, :touch, :set hidden, :sort size, :!COMMAND … Every
  key sequence can be changed; the mode line shows the mode and the keys typed so far.
- Added: **Settings → Configure Toolbars…** (also in the menu and on a right click on the tool bar), as in Dolphin:
  available and current actions, the location bar and separators, in any order; actions before the location bar
  sit left of it. Without the menu button on the tool bar the menu bar shows.
- Changed: the default tool bar is Back, Forward, Up and the view mode, the location bar, then Disk Usage, Split, Sort
  By, Search and the menu.
- Changed: tabs no longer stretch across the bar. They have one fixed width and all get narrower by the same amount
  when they don't fit; the "Tabs span the available width" style is gone.
- Changed: the window is laid out like Dolphin's. The tool bar has Back, Forward, a view settings button showing
  the current view mode (modes, sorting and columns in its menu), the location bar (both views' side by side in
  split view; above each view when the tool bar is hidden), Disk Usage, Split ("Close" while split) and Search. Up
  and Home stay in the Go menu (<kbd>Alt</kbd>+<kbd>Up</kbd>, <kbd>Alt</kbd>+<kbd>Home</kbd>), Filter on
  <kbd>Ctrl</kbd>+<kbd>I</kbd>. Tabs have one fixed width (220 px) with the name centred; when they don't fit, all
  get narrower by the same amount, and only below 80 px does the tab bar scroll (or tabs are as wide as their names:
  Interface → Folders & Tabs → Tab style). The status bar shows "Zoom:" and the free space as "N GiB
  free", which opens the drive's usage.
- Changed: **Configure Beluga** is laid out like Dolphin's settings: Interface (Folders & Tabs, Previews,
  Confirmations, Panels, Status & Location bars), View (General, Content Display, Icons, Compact, Details),
  Context Menu, Trash and Keyboard Shortcuts, as icons in a sidebar with a search field; forms with the labels on
  the left; **Restore Defaults** for the page shown, **OK**, **Cancel** (takes back the changes, which show while
  you make them) and **Apply**.
- Fixed: context menus and other popovers use the theme's popover colours (`popover_bg_color`,
  `popover_fg_color`); style sheets that only colour `popover` (pywal, Noctalia) left them in GTK's grey. Menu rows
  are more compact, so the longest context menu (a folder's) is 502 px instead of 678 px and fits on a 1080p screen
  without scrolling.
- Added: complete translations for Czech, Slovak, German, French, Spanish, Italian, Brazilian Portuguese, Polish,
  Russian, Ukrainian, Dutch, Japanese and Simplified Chinese (703 of 704 messages; before: about 240). They live in
  `po/extra/` and survive a new import from KDE's catalogs.
- Added: a **Disk Usage** button in the tool bar (and **View → Panels → Disk Usage**, <kbd>Shift</kbd>+<kbd>F11</kbd>)
  opens Disk Usage as a pane on the right of the window, where the Information panel goes; it follows the folder
  you're in. **Tools → Disk Usage…** still opens a window of its own.
- Added: **View → Show Statusbar** (also in the Settings menu) hides and shows the status bar; it has no default
  shortcut and can get one in Configure Beluga → Keyboard Shortcuts.
- Added: the Information panel shows audio and video details like `ffprobe`: duration, format, bit rate, tags
  (title, artist, album, track, date, genre, …), cover size and each stream's codec, size, frame rate, pixel format,
  sample rate, channels and bit depth. They come from FFmpeg's libavformat, an optional build dependency
  (`-DBELUGA_FFMPEG=AUTO|ON|OFF`).
- Added: **View → Act as Administrator** asks for the administrator password with polkit (`pkexec`) and opens a
  separate Beluga window as root, with a warning bar and "(Administrator)" in its title, in your theme. It warns
  first (Configure Beluga → Confirmations). `sudo beluga` is not refused: a root Beluga finds your Wayland
  display, makes a runtime folder and a D-Bus session of its own and doesn't write into your session's folders.
- Added: `beluga --detach`, like kitty's: returns to the shell prompt at once, keeps running after the terminal
  closes, and opens the current folder when no location is given.
- Added: **Open in Beluga** in an archive's context menu.
- Changed: archives open in their program by default (double-click); turn on Configure Beluga → General → Open
  archives as folders to browse them in Beluga instead. Archives with no program set up still open in Beluga.
- Changed: the name index includes hidden files and folders, so searches with hidden files use it too (shown only
  when hidden files are asked for). The cache folder and other drives mounted in the home folder are left out of
  the index and read from the disk, so searches now also find files on those drives. On a home folder with 1.6
  million indexed names a search takes about 10 ms (32 ms with hidden files); `find` takes 0.78 s. The index is
  stored more compactly (`index-v2`; the old file is removed).
- Changed: with **Stay on this drive**, the Disk Usage column shows "other drive" for a drive mounted inside the
  folder (such as a music folder on another disk) instead of its size.
- Changed: new defaults: filter bar shown, full path in the location bar, folders from other programs open in a
  new tab, tab bar always shown, new tabs after the last one, closing split view closes the inactive view,
  full-width status bar with zoom slider, Copy To/Move To in the context menu, Disk Usage column in Details,
  preview size limits of 20 MiB (local) and 5 MiB (remote), hidden folders in the Folders panel, apparent sizes in
  Disk Usage, and maximized windows. Existing settings are kept.
- Changed: windows report the class `Beluga` (Hyprland's `class`, X11's WM_CLASS) instead of the application ID
  `org.beluga.Beluga`, so window rules can match `Beluga`. The desktop entry has `StartupWMClass=Beluga` so
  taskbars still find its icon.
- Added: a file chooser for other programs through xdg-desktop-portal (`beluga --portal`), laid out like KDE's
  Dolphin-based dialog: Places, a Beluga view, back/forward/up, view modes, hidden files, new folder, name, file
  types and the program's options. Open, open several, choose folders, save, save several. Nothing changes until
  `org.freedesktop.impl.portal.FileChooser=beluga` is set in portals.conf (see README).
- Added: an index of the names in your home folder for instant name and type searches (about 10 ms for 360 000
  names, against 145 ms for `find`), kept current without a daemon by re-reading only folders whose time
  changed; hits are checked on the disk. Saved in `~/.cache/beluga`; Configure Beluga → General turns it off.
- Added: disk usage is remembered. The Disk Usage window shows the last scan of a folder or of a folder above it at
  once and reads again after 10 minutes or on Rescan; the Disk Usage column shows remembered sizes at once and
  reads a folder again only when it changed or its size is older than 10 minutes.
- Added: zip, tar (any compression), 7z, rar and ISO files open like folders (libarchive, no gvfs needed; turn it
  off in Configure Beluga → General). Read only: copying or dragging entries out extracts them, with the usual
  "already exists" questions, and double-clicking a file opens an extracted copy (programs and desktop entries
  open as text). Typed paths such as `~/x.zip/docs` work too. Entries that try to leave the target folder
  (`..`, absolute paths) are skipped. libarchive is now required to build.
- Added: **View → Remember View for This Folder** (also in the toolbar's view menu and the folder's context menu)
  gives one folder its own view mode, sorting and columns while the others keep the shared style. Turning it off
  returns the folder to the shared style. **Adjust View Display Style** can now apply to the current folder (and its
  subfolders) when all folders share one style, and "All folders" sets the shared style and clears the folders'
  own settings.
- Added: **Disk Usage** (Ctrl+Shift+U, Tools → Disk Usage…, a folder's context menu): a tree of what takes up the
  space in a folder, biggest first, with share bars and file counts, like dust. It reads folders on all CPU cores
  and counts hard links once (2 million files under `/usr`: 0.3 s with a warm cache, the same total as `du`).
  Disk usage or apparent size; optionally stays on one drive. Double-click opens an entry in Beluga.
- Added: a **Disk Usage** column for the Details view (Configure Beluga → View → Details, or per folder in Show
  Additional Information): the space each file and each whole folder takes up on disk, read in the background,
  with a bar for its share of the folder. It can be sorted (also in Sort By) and grouped by.
- Changed: searching local folders, folder sizes in the views and the size in Properties use the same parallel
  reader instead of GIO. Search still needs no index (no Baloo).
- Changed: Beluga has its own icon (`org.beluga.Beluga`) instead of the system file manager icon: a folder in the
  style of Dolphin's icon, with a beluga where Dolphin has its dolphin.
- Fixed: typing in the location bar, the filter, the search field or an inline rename no longer triggers
  shortcuts. Delete used to move the selected files to the trash, and Backspace, Space, `/`, Ctrl+C/V/X/Z/A
  acted on the files instead of the text.
- Fixed: removing an entry from the Places panel's context menu froze Beluga.
- Fixed: dragging an entry in the Places panel to reorder it always moved the first entry.
- Fixed: opening a broken `.desktop` file crashed Beluga.
- Fixed: closing a window while a paste, drop, duplicate or device mount was still running could crash Beluga.
- Fixed: closing a window while a "File Already Exists" question was open left that copy or move hanging.
- Fixed: Paste waited for the program that owned the clipboard and froze the window when it was slow; long
  lists of copied files were cut off at 1 MiB.
- Fixed: "Apply to all subfolders and files" in Properties → Permissions also changed the owner, group or others
  permissions you didn't touch.
- Fixed: deleting an item in the Trash, or moving it out, left its `.trashinfo` file behind.
- Fixed: "Extract Here" overwrote existing files and "Compress to .tar.gz" overwrote an existing archive. Both
  now keep existing files; the archive gets a free name such as `name (1).tar.gz`. Existing `actions.conf`
  files with the old default commands are updated.
- Fixed: custom actions run in a terminal ignored `%d` in the terminal command.
- Fixed: selecting files in a remote folder (sftp, smb) queried the server on every click.
- Fixed: a negative zoom level in `viewprops.conf` gave negative icon sizes.

## 0.1.0

First release of Beluga, a rewrite of KDE's Dolphin with plain GTK 4.

- Added the Icons, Compact, Details and Columns views, with grouping, previews, expandable folders in Details
  and resizable columns.
- Added tabs (reorder, detach, reopen closed tabs) and split view with copy/move to the other view.
- Added the Places, Folders and Information panels. The Information panel shows image dimensions and the
  duration of audio and video files, and plays them.
- Added threaded copy, move, link, rename (inline and batch), duplicate, trash and delete with conflict dialogs
  and undo/redo.
- Added the freedesktop.org trash (restore, empty, age and size limits), search by name and content, UDisks2
  devices, thumbnails from the shared cache, `.thumbnailer` programs and Tumbler.
- Added <kbd>F4</kbd> to open your terminal, custom context menu actions, and Configure Beluga with the settings
  Dolphin kept in KDE System Settings.
- Added the `org.freedesktop.FileManager1` D-Bus service and `--daemon`.
- Added translations for 61 languages, taken from Dolphin, KDE Frameworks and GTK where the text is the same
  (about 40% of the messages).
- Removed everything that needs KDE: the Konsole panel, the Help menu, KDE-only actions, Baloo metadata and
  version control plugins.
