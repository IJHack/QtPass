# Changelog

## [Unreleased] — 2.0

The verified 2.0 backlog ([#1682](https://github.com/IJHack/QtPass/issues/1682)
and its successor [#1812](https://github.com/IJHack/QtPass/issues/1812),
umbrella [#908](https://github.com/IJHack/QtPass/issues/908)).

### Upgrade Notes

- **Signed stores: update together.** A recipient list QtPass writes for
  a store with a signing key now names the store it is for, and a device
  that has seen a store's ID refuses a newly saved list without one. So a
  list saved by a teammate still on 2.0-rc3 or older is refused by an
  updated QtPass until someone on the new version saves those recipients
  once more. Lists already accepted keep working, and lists written by
  plain `pass` are not affected
  ([#2050](https://github.com/IJHack/QtPass/issues/2050)).
- **"Add folder" no longer copies the recipients.** A new folder has no
  `.gpg-id` of its own and uses its parent's recipients, as with `pass` (and
  as QtPass already did with a signing key), until the users dialog gives it
  a list. A copy made by an earlier version stays and keeps its recipients
  when someone is removed above it: the users dialog now names up to five
  folders below with a list of their own, and folders it could not read
  (hidden folders too, except `.git`). In a store without a signing key,
  remove a copy you do not need, then use "Re-encrypt all passwords" on that
  folder: its entries stay encrypted to whoever they were encrypted to until
  then. With a signing key, open the users dialog for that folder instead,
  untick anyone who should no longer read it, and save: a list this device
  has accepted is not replaced by the parent's when it is deleted, and
  saving into that folder then stops with "Recipient list missing" (scan
  finding ANT-2026-3I1PV36T).
- **"Hide password" hides more.** With it on, fields that name a secret
  (PIN, PIN code, PUK, CVV, CVC, secret, token, key, passphrase, password,
  recovery, answer, seed, mnemonic, as whole words) are behind the eye
  button too.
  For only the password, as in 1.8, switch off Settings › Display › "Also
  hide other secrets"; the words next to it can be changed, and "Default"
  puts the set back.
- **Autoclear puts the previous clipboard back.** As `pass -c` does, when
  the clipboard autoclear runs, what was on the clipboard before the copy
  comes back instead of an empty clipboard, unless something else was
  copied meanwhile. That text stays in QtPass's memory until then. Settings
  › Clipboard › "Restore the previous clipboard" switches it off.
- **Git stops at the store, as with `pass`.** In native Git mode a store
  without a Git repository of its own no longer uses one in a folder above
  it. A store kept inside a larger repository on purpose needs Settings ▸
  Git ▸ "Use a Git repository in a folder above the store", or pull, commit
  and push fail with Git's error that there is no repository. With the
  `pass` backend nothing changes: `pass` has always stopped there.
- **New store folders and Git's files are private: umask 077, as with
  `pass`.** A store shared through group permissions on one machine needs
  `PASSWORD_STORE_UMASK` set (for example `007`), as `pass` itself does.
- **WSL with a signing key: pass inside WSL now checks the signature.**
  QtPass never handed the signing key to `pass` running in WSL, so `pass`
  there did not check `.gpg-id.sig`. It does now: with a signing key set,
  the store needs a signed `.gpg-id`, and WSL's own GnuPG needs that key
  imported, or `pass` refuses to save and re-encrypt. The password length
  and character set did not reach WSL either; they do now.
- **Qt 6.8 or newer.** Qt 5 support ended with 1.8; `qmake` refuses older Qt
  with a clear message. Packagers building 1.8.x against Qt 5 need the
  `1.8` branch for that.
- **The macOS dmg needs macOS 14.4 or newer.** It ships Qt 6.12, which
  supports macOS 14.4 and later; 1.8 and the 2.0 release candidates up to
  rc4 run on macOS 13. The Windows installer still runs on Windows 10.
- **Ctrl+Q quits.** It used to close the window, which with "hide on close"
  meant hiding to the tray; that is Ctrl+W (File ▸ Close window) now. The
  window close button and Alt+F4 behave as before.
- **The menu bar is off by default** so the window looks as it did. Alt
  shows it for as long as it is used, so Alt+F and the other mnemonics work;
  Ctrl+M, Settings ▸ Show menu bar or the tray menu keep it on, and the
  choice is remembered. On macOS the bar is the system's and always there.
- **Settings moved, stored values did not.** Clipboard and panel autoclear
  are one number each (0 is "Never"), the two template checkboxes are one
  choice, and "Show menu bar" / "Show process output" are toggles in the
  Settings menu instead of the settings dialog. Existing configuration files
  are read and written with the same keys.
- **Profile names ignore case.** "Work" and "work" are now the same name on
  every system. If two of your profiles have names that differ only in case,
  Settings does not save until you rename one; see the
  [FAQ](FAQ.md#settings-wont-save-another-profile-already-has-this-name).
  On Windows they were already one profile, and one replaced the other.
- **Generating a GPG key asks for a passphrase.** Leaving the fields empty
  used to produce an unprotected private key silently; now OK waits until a
  passphrase is typed twice or "No passphrase" is ticked on purpose.
- **A link inside the store is not part of it.** A symbolic link or NTFS
  junction found in the store (a shared repository can carry one) is skipped
  by re-encryption and search and refused by show, edit, add, move, copy and
  re-key, with a message; deleting one removes the link. The configured
  store root itself may still be a link. See SECURITY.md.
- **Debug output** comes from the `qtpass` logging category in every build:
  `QT_LOGGING_RULES="qtpass.debug=true"` turns it on, no debug build needed
  (see the FAQ). The `#ifdef QT_DEBUG` tracing is gone.
- **Linux AppImage**: new, attached to every release; needs glibc 2.39 or
  newer (Ubuntu 24.04, Debian 13, Fedora 40). It bundles Qt only and uses the
  system's `pass`, `gpg` and `git`.
- **Packagers**: the AppStream metainfo installs as
  `org.qtpass.QtPass.metainfo.xml` (was `qtpass.appdata.xml`); `main/main.pro`
  installs the desktop file, metainfo, icons and man page; the RPM spec
  follows; the Flatpak manifest drops `rename-appdata-file` with the 2.0 tag.
- **Some OTP entries give no code instead of a wrong one.** An
  `otpauth://` URI naming a hash function QtPass does not have
  (`algorithm=SHA384`, `MD5`) is refused, where 2.0-rc3 and earlier gave the
  SHA-1 code; that code was only right where the service really uses SHA-1
  under the wrong label. A bare secret with characters a secret is not
  written with (anything but letters, digits 0 to 8, spaces, `-`, `.`, `_`
  and `=`) is refused too. Such an entry shows "Invalid OTP secret" in the
  edit dialog: correct the `algorithm`, or write the secret without the
  extra characters.
- **A `.gpg-id` line naming only a subkey needs `!`.** A key ID or
  fingerprint that your keyring has only as a subkey of a key, not as a key
  of its own, is now refused unless the line ends in `!`: gpg would encrypt
  to the key that holds it, which is someone else's when that person bound
  your colleague's key to theirs. A folder with such a line cannot be saved
  to until the line names the primary key, or ends in `!` to mean exactly
  that subkey. The users dialog keeps such a line as written and names the
  key that holds it (scan finding ANT-2026-ZQIJE21W, see the FAQ).
- Still true from 1.8: the macOS `.dmg` is not signed or notarized (see the
  [macOS page](https://qtpass.org/macos), [#1542](https://github.com/IJHack/QtPass/issues/1542))
  and the Windows installer is not code-signed ([#1643](https://github.com/IJHack/QtPass/issues/1643)).

### New Features

- "Hide password" also hides the other secrets an entry holds: every
  field whose name holds one of a configurable set of words (a PIN, a CVV,
  an API key, a recovery code) gets the eye button, and no link button, as
  the password does. Matched as whole words in any case, so "key" hides
  "API key" but not "keyboard layout"; also as names are written in APIs
  and configuration files (`apiKey`, `api_key`, `PIN2`) and in the plural
  ("Backup tokens"), which 2.0-rc3 showed in clear. "Also hide other
  secrets" switches it off
  ([#2054](https://github.com/IJHack/QtPass/issues/2054)).
- Templates can mark secret fields: a comment line `# secret: pin, tan` in
  a section of the store's `.templates` file, or in the template in the
  settings, hides those fields like the password while "Hide password" is
  on. A mark counts for every entry of the store, since QtPass can't tell
  which template an entry was made with; `pass` and QtPass 1.8 read the line
  as a comment. A line hidden as a secret, by a mark or by a word, is taken
  out of the notes below the fields even when the template doesn't list it.
  And "Hide every field" puts all fields behind the eye button, for shared
  screens; the notes and the OTP code stay visible
  ([#2054](https://github.com/IJHack/QtPass/issues/2054)).
- Restore the previous clipboard after autoclear, on by default, as
  `pass -c` does: text only, for the clipboard and the primary selection
  each, and only when QtPass's own copy is still there
  ([#2058](https://github.com/IJHack/QtPass/issues/2058)).
- Git commits are signed when the store asks for it, as `pass` signs its
  own: with `git config pass.signcommits true` (in the store's repository or
  the user's Git config), QtPass's commits get `-S` too, with Git's own
  signing setup (`user.signingkey`, `gpg.format`). A commit that cannot be
  signed fails and says so, rather than going in unsigned.
- Windows code signing through the [SignPath Foundation](https://signpath.org/):
  when SignPath is configured, the release workflow has `qtpass.exe` and then
  the installer signed, each after manual approval in SignPath; without it
  the installer is built unsigned as before. The bundled Qt libraries stay as Qt
  ships them. `qtpass.exe` and the installer now carry product name and
  version information ([#1643](https://github.com/IJHack/QtPass/issues/1643))
- Field names in the password dialog can be edited in place: double-click a
  `key: value` field's label (or use Rename in its context menu) to change
  the key; the × at the end of the value, or the context menu, removes the
  field. Applies to the fields
  "Show all fields templated" creates from the entry; the template's own
  fields keep their names (#132)
- A Linux AppImage (`QtPass-x.y.z-x86_64.AppImage`) is built by CI and
  attached to every release next to the Windows installer and the macOS dmg.
  It bundles Qt only and uses the `pass`, `gpg` and `git` already on the
  system, so the existing store, pinentry and smartcard keep working with no
  sandbox permissions to grant. Needs glibc 2.39 or newer (Ubuntu 24.04,
  Debian 13, Fedora 40) [#1803](https://github.com/IJHack/QtPass/pull/1803).
  It runs natively on Wayland as well as X11
- Build provenance for release assets: the Windows installer, macOS dmg,
  AppImage and source archives are now accompanied by a signed SLSA
  provenance attestation (`QtPass-x.y.z.intoto.jsonl`) recording the exact
  workflow run and commit that produced them, checkable with
  `gh attestation verify <file> --repo IJHack/QtPass`. Complements, rather
  than replaces, the maintainer's detached GPG signature on each asset
  ([#1988](https://github.com/IJHack/QtPass/issues/1988))

### Security

- **A recipient list removed before this device used it is missed.** With a
  signing key, QtPass does not fall back to a parent folder's list when a
  folder's own list is gone. It only knew the lists it had accepted or
  written, though. A folder's list that was in the store when this device
  first opened it, and that nothing had been saved under here yet, could be
  removed by someone who can push. The folder's entries counted as saved
  here since that first open, so a save over one of them, or a new entry
  there, was encrypted for the parent folder's readers without a question.
  The same went for the list of a folder above one this device had saved
  in, for the list of a folder it had renamed, and with the `pass` backend
  for a list it had written through Users. QtPass now notes the list of
  every folder when it first opens a store, and the lists that apply each
  time it saves, moves or copies something. A noted list that is gone
  gives "Recipient list missing", with both backends. A store that a 2.0
  release candidate opened gets its lists noted once, at the next start. A
  first open that cannot note the lists takes no entry as saved either.

  What changes for you: when a teammate removes a folder's own list on
  purpose, saving in that folder stops on every device that had opened the
  store, until a holder of the signing key opens Users for the folder and
  saves. Before, that happened only on devices that had used the list. The
  same goes for a folder you delete or rename yourself and later make again
  under its old name. Not covered: a list that came in with a pull after
  the first open and was removed again before this device saved in or below
  its folder.

- **An entry you move, copy or re-encrypt does not count as saved here.**
  With a signing key, the native backend asks "Give this entry new readers?"
  in folders that take a parent folder's recipient list: before a save over
  an entry that this device neither saved nor found when it first opened the
  store, and before a new entry in a folder of such entries. Someone who can
  push may have renamed the folder past its own list. Renaming, moving or
  copying such an entry, or a folder it was in, and every re-encryption
  counted it as saved here, and that question did not come. A path you had
  moved an entry away from or deleted it at also counted for good, so what
  was pushed back under the old name was not asked about either. Now only a
  save counts. What you saved still counts after you move or copy it, and a
  path you emptied no longer does.

  With the native backend, a folder whose signed recipient list is missing
  can no longer be moved or renamed, alone or inside another folder, and its
  entries cannot be moved or copied: under the new name nothing would have
  told that a list was gone. Nothing can be moved or copied into it either.
  You get "Recipient list missing", as on a save there. And what is still
  being moved cannot be copied over or deleted until that has finished.

  What changes for you: in those folders the question comes more often. An
  entry a teammate made after this device first opened the store is asked
  about at your first edit, also after you moved it or re-encrypted the
  store. So is an entry of your own after you move it into a folder that
  holds only entries this device does not know. In a folder with its own
  recipient list nothing changes: an edit there is asked about only when it
  gives the entry a new reader. What a 2.0 release candidate already counted
  as saved stays so.

- **A click meant for something else is not taken by the tree.** A click on
  a content search result shows the tree where the results were. The second
  click of a double-click, or a third, landed on the tree row under the
  pointer: another entry, which was shown, copied with "Always copy", or
  opened for editing. The same happened when a search ended between two
  clicks on the tree, when the store was listed again or a filter was
  applied between them, and on a double-click on a profile in the selector,
  on a menu item or on a dialog button that lay over the tree. The tree and
  the results now take no click that is the rest of a double-click, or of a
  series of fast clicks, which began on something else, and none made within
  a double-click interval of the click before it when another row came up
  under the pointer in between. That goes by the time the system gives for
  each click. On X11 that is when the click was made, so it holds however
  long QtPass was busy; Windows, macOS and Wayland were not checked for it.
  For one double-click interval after the tree and the results trade places,
  a new search shows its results, the profile changes, Settings is closed
  with OK, the dialog of an entry closes after saving or a re-encryption
  ends, what came up under the pointer takes no click at all. The interval
  runs from when QtPass is free to handle input again. A button release, a
  drag or a right-click menu whose press the tree did not get, such as a
  press made while it was greyed out, no longer counts for the row pressed
  last. What is lost: a click in that one interval does nothing. Wait a
  moment and click again; a click that follows so fast that it counts as a
  double-click is dropped with the first, and fast clicks at one spot that
  began on something else stay dropped until you pause.
- **A search that ends right after a click on the selected entry keeps its
  results.** A click on the selected entry deselects it one double-click
  interval later, and that cleared the search results too, also when they
  had come up in the meantime.
- **An entry moved to a name that a folder already has is refused.** With
  Git and the native backend, moving or renaming an entry to where a folder
  of the same name was (for `wifi` into `team/`, a folder `team/wifi.gpg/`)
  put the entry inside that folder: `git mv` does that and reports success.
  QtPass then took the whole folder for what was moved and re-encrypted
  everything in it for the recipients of the destination, without a
  question. Someone who can push to the store and is on the destination's
  list could put copies of entries they cannot read in such a folder and
  wait for the move. QtPass now shows "Move failed" and moves nothing when
  the name the entry would get is a folder. If a folder takes the name while
  the move waits for its turn, or a moved folder lands inside one that took
  its name, QtPass says so, re-encrypts nothing there, does not count what
  is there as saved from this device, and stops pushing automatically until
  a re-encryption of that folder finishes or QtPass is started again; a push
  by hand still goes.
- **A move, rename or copy goes to the name you gave, never into a folder
  of that name.** Both backends took the destination for "a folder to put
  it in" whenever a folder of that name existed at the moment they ran, and
  for a new name otherwise. So a rename to the name of a folder next to it
  moved the item into that folder, and a folder that took the name between
  your choice and the move (a pull, another program) got the item. With the
  native backend what that folder held then passed for what you moved and
  was re-encrypted for the recipients there; `pass mv` re-encrypts the
  whole folder it moves into. Someone who can push to the store could put a
  folder of the right name in place and wait. QtPass now works out the
  final path itself, from the folder you dropped on, and the backends treat
  it as a name only:
  - a folder that already has that name is refused, not entered, with both
    backends; `pass` is not started;
  - renaming a folder to the name of an existing folder is refused (it was
    put inside that folder);
  - the folder to move into must exist: one that is gone gives a message,
    not an entry named after it, and `pass` no longer makes it again
    without its recipients list;
  - a name that leaves the store (`..` typed in "Rename") is refused: the
    native backend would have put the entry beside the store;
  - a rename to the name an entry already has says so (the native backend
    did nothing, without a word);
  - if what you dragged or renamed is no longer an entry, or no longer a
    folder, when the questions are answered, QtPass says so and changes
    nothing.

  What you lose: typing the name of an existing folder in "Rename" no longer
  moves the item into that folder. Drag it there, or type `folder/name`.
  With the native backend, an entry renamed to the name of a folder beside
  it becomes an entry of that name next to the folder. With the `pass`
  backend you also lose three things `pass mv` itself does: `folder/name`
  in "Rename" no longer makes a folder that is not there, an entry cannot
  go into a folder that holds a folder of the entry's name (`pass` would
  put it inside that one), and a folder cannot get a name that ends in
  `.gpg` (`pass` takes it for an entry from then on). QtPass checks before
  `pass` runs; a folder that takes the name after that check is still
  entered by `pass` itself.

- **"Force overwrite?" is about one entry.** An entry dropped on another
  entry asks before it replaces that one. After a No, the drop was still
  handed to the backend as "not forced", which looked at the store again:
  if the entry dropped on had become a folder meanwhile, the dragged entry
  was moved or copied into it, and with the `pass` backend `pass mv` ran.
  A No now ends the drop. After a Yes, the native backend refuses when a
  folder is at either end, so the entry no longer goes into a folder that
  took the place of the entry asked about.
- **A drop at the edge of a folder's row is refused.** In the store tree,
  an entry let go on the upper or lower edge of a folder's row (about a
  third of its height) went to the folder one level up, not into the folder
  under the pointer. It was re-encrypted for that folder's readers, and
  pushed with automatic push on, without a question. A drop on the line
  between a folder's row and the row next to it now does nothing: let go on
  the folder's name to move an entry into it. The upper edge of the first
  row below a folder, also below an open folder's contents, is such a line
  too. A drop between two entries of one folder still goes to that folder.
- **The question about new readers shows a name as it is written.** Before
  a save that would give an entry new readers, QtPass asks, and the question
  starts with the entry's path. The box read its text as rich text when it
  looked like it, so a folder a co-writer had named `private<title>` left
  only "private" in the box: the readers and the warning were gone, and a
  longer name could put a question of the co-writer's own wording there.
  The question is plain text now, as the other boxes that quote a name
  already were: the name shows as written, and the readers are in the box.
  A long path is shortened in the middle. A question of more than 4,000
  characters (some dozens of readers) shows its start and its end with "…"
  between, and all of it (up to 256 KB) under "Show Details...": read that
  before you save. The label of "New folder", which names the folder the
  new one goes into, is plain text too.
- **The first-run wizard keeps a key unticked.** On "Your key", a key the
  user had unticked was ticked again when the key dialog closed (a key made,
  or the dialog cancelled) and after Back and Next, and Finish wrote it to
  the new store's recipients. That matters for a key others hold too, such
  as a shared team key. The page now keeps the user's choice for every key
  it listed before, also over a listing in between that fails; a key ticked
  by hand stays ticked as well.
- **Re-encrypt keeps the profile's own Git settings.** With the native
  backend and a profile that has its own "Use Git" or "Automatically push",
  Share > Re-encrypt, or Yes to "Re-encrypt these too?", put QtPass on the
  Git page's settings until the next settings save or restart. With Git off
  on the Git page, nothing was committed or pushed after that: someone taken
  out in Users stayed on the shared list, and nothing said so. The other way
  round, a profile with Git off had its changes committed and pushed.
- **Users: a second line that names someone is their row, not a nameless
  row of its own.** Two lists a member of an unsigned store could push left
  that member in `.gpg-id` after the user unticked them. In both, a second
  line naming the member (their keygrip, their address, their own subkey
  with `!`) was shown as a ticked row of its own, "Matches more than one
  key; kept as written", with no name on it, and OK wrote it back.
  - A line of 20 hex digits names no key, but one that ended in the ID of
    the member's subkey was counted as a second key holding that subkey. A
    line kept as written is no longer looked at as a key.
  - With a subkey that two keys hold (the member bound a colleague's subkey
    to their own key), every line except a key's own fingerprint was kept
    as written. Now a key ID or fingerprint ticks the one key that holds
    it, and for any other line QtPass asks gpg which keys it looks at: one
    key is that key's row. A line for one exact subkey (`...!`) is still
    written as that line while its row stays ticked.

  What still stays a ticked row of its own, in the list until that row
  itself is unticked:
  - A line gpg looks at more than one key for: an address two keys carry, a
    `group` in gpg.conf, the keygrip of a subkey that a second key holds
    too, or any line when gpg.conf adds a recipient of its own. The row is
    now named after those keys ("Matches Alice, Mallory; kept as written"),
    so it shows whom it may keep in the list.
  - In a list with a shared subkey, every address, name or keygrip line
    after the tenth, and any such line gpg names no key for ("Not checked;
    kept as written"). gpg is asked about ten lines at most, and opening
    Users for such a list takes a little longer for those calls.
  - A key ID or fingerprint that two keys hold ("Held by more than one key;
    kept as written"), with the warning that names both, as before.

- **A click on a folder's arrow no longer deselects the folder.** Opening or
  closing the selected folder with the arrow in front of its name counted as
  a second click on it, and a moment later the folder was deselected. Users
  from the toolbar was then for the whole store: ticking someone there gave
  them every entry, not the one folder. Nobody else has to do anything for
  this. The highlight did go away, and the dialog now says which folder it
  is for. Now the arrow opens or closes the folder and leaves the selection
  as it is. A click on the name of the selected folder still deselects it.
- **The attributes pin follows no link.** At every start, with Git off too,
  QtPass adds its byte-for-byte lines to the `info/attributes` of the store's
  repository. It read and wrote that file by name. Someone who can write the
  store folder through a tool that carries links and `.git` (a synced or
  shared folder; `git pull` cannot deliver a `.git`) could make the name a
  link to a file of yours. QtPass then appended its lines to that file. With
  a link that the read and the write resolve differently, it copied the file
  into the store instead, where the other writers read it: a private key file
  of GnuPG, for example. A FIFO under that name, or as `commondir`, kept
  QtPass from starting, and a very large file took all memory. QtPass now
  reads `info/attributes`, a `.git` file and `commondir` only as regular files
  of at most 1 MiB, follows no link below the repository folder, and replaces
  the file without opening its name. Where one of them is a link, or
  `info/attributes` or `commondir` is no regular file of that size, QtPass
  leaves it alone, does not pin, and says so in the log. An `info/attributes`
  you made read-only is left alone too, as before. Not closed yet: a `.git`
  file or a `commondir` can still name another repository, which then gets
  the lines.
- **Users is for the folder the tree shows as chosen, and says which.** With
  nothing selected, Users is for the whole store. It went by the tree's
  current row instead, and a row can be current without showing as chosen:
  after Cancel in Users or in Add password, the keyboard focus made the first
  row current, and a row selected inside a folder stays selected when that
  folder is collapsed again. Unticking someone then wrote a recipient list for
  that one folder and left the store's own list as it was, so they kept
  reading every other entry and whatever was saved later; ticking someone
  gave them only that folder. Nobody else has to do anything for this. Now
  Users, Add password and Add folder go by the selected row. Users also takes
  a row hidden in a collapsed folder as nothing chosen, and is greyed out
  while content search results cover the tree, as Edit and Delete are. The
  dialog names the folder it is for, or says it is for the whole password
  store. A row that only has the keyboard focus frame (after Tab into the
  tree) no longer counts as chosen: the row that shows as selected does.
  Space selects the row with the frame, and an arrow key the row it moves
  to. Space is also the tree's type-to-find key: it can go to a name that
  starts with a space instead. A reload of the tree no longer selects such a
  row either.
- **Moving a folder asks before a planted entry gains readers.** With the
  native backend, a folder moved to where another recipient list applies was
  re-encrypted whole, whatever its entries were encrypted to. Someone who can
  push to a shared store could put a copy of an entry they cannot read in that
  folder, a hidden sub-folder included, and had it re-encrypted to their key
  once the folder moved. Now only whom the move adds gains the entries that
  moved; any other entry that would gain a reader is left as it is and asked
  about, as the `pass` backend already did. A moved or copied entry is also
  asked about when the pull before the re-encryption changed it, or changed
  the recipient list where it landed. Reported by [Inanna Malick](https://github.com/inanna-malick).
- **Adding someone in the Users dialog gives them the entries the folder had
  then.** With the native backend and automatic pull on, saving the list pulls
  before it re-encrypts, and whom you added also got the entries that pull
  brought in or changed. Someone who can push could have a copy of an entry
  they cannot read land that way, after you had looked at the folder. Such an
  entry is now left as it is and asked about, and so is one in a sub-folder
  whose own recipient list that pull removed.
- The Windows installer, the macOS dmg and the AppImage ship the newest Qt
  6.12 patch release instead of Qt 6.8.3 (Windows, AppImage) and 6.11
  (macOS). Open-source Qt 6.8 gets no more patch releases, so Qt fixes no
  longer reached those builds. This brings the Qt fixes for
  CVE-2026-131915 (`QXmlStreamReader`) and CVE-2026-95611 (Qt SVG), which
  the code of QtPass itself does not reach. CVE-2026-124650 (a crash when
  Qt loads a crafted font from the system) is not fixed yet in any
  open-source Qt release; the installers get that fix with the next build
  after Qt releases it in 6.12
  ([#2589](https://github.com/IJHack/QtPass/issues/2589)).
- The pass backend says so when a delete was not committed. `pass rm` exits
  0 whatever its `git rm` and commit did, so an entry could be gone here
  while a pull, or a teammate's copy, still had it, and nothing told you.
  After a `pass rm`, QtPass now asks Git and names what it did not record
  ("Deleted, not committed"), as it does after a save (scan finding
  ANT-2026-V9DS85ER).
- Pulling a commit that rewrites thousands of entries in one folder no
  longer freezes the window. The tree let Qt watch every folder it listed,
  and Qt finds each changed row by a linear search, so anyone who could push
  to a shared store could freeze QtPass for everyone who pulled, for about
  half a minute with 20000 entries and longer with more. QtPass now watches
  the listed folders itself and, once they are quiet for a moment, lists the
  store again, keeping the expanded folders, the selected entry and the
  scroll position: under a second for the same 20000 entries (scan finding
  ANT-2026-OJ33F28Z).
- A gpg, Git or pass run that will not end can now be stopped. QtPass runs
  them one at a time and waited for each without limit, so a store entry
  crafted to keep gpg busy for minutes held up every later show, save and
  Git step, while the window looked usable again after its 30-second
  watchdog. When that watchdog fires while a run still goes, a Stop button
  in the status bar names it and ends it, and what is queued behind it goes
  on. For a run that changes the store, such as `pass init` or a Git step,
  it asks first, as stopping one can leave it half done. Nothing stops a run
  by itself, as a decrypt may be waiting for a passphrase. On Windows only
  the command QtPass started is ended, not what it started in turn, such as
  the gpg inside WSL (scan finding ANT-2026-5ZCF42YU).
- A recipient list is no longer accepted as signed when its signing key is
  held by more than one key. gpg judges a signature by the key it picks for
  the signing key and reports a revocation only for that one, so someone
  holding a revoked signing key's secret could bind it as a subkey of their
  own key and have gpg call a list they signed good. Such a signature is now
  refused, as a recipient line held by more than one key already is, and the
  message names both keys. Lost convenience: binding a key as a subkey needs
  only its public part, so anyone whose key update you import can make every
  signed list be refused this way; delete the key that claims your signing
  key to undo it (scan finding ANT-2026-51HP7K09).
- A mail address in a recipient list now encrypts only to a key with exactly
  that address. gpg reads a bare address as part of a user ID, so
  `bob@example.com` also matched a key for `notbob@example.com`, and once
  Bob's key had expired or was missing, the entry was encrypted to that
  other key without a word; a signed list did not help, as it signs the
  address. The native backend now hands an address to gpg in angle brackets,
  gpg's exact form, and the Users dialog ticks keys by the same rule, so it
  no longer ticks such a key and writes it into the list. Lost convenience:
  a line that relied on matching part of an address matches nothing; write
  the whole address or the key's fingerprint. The pass backend passes the
  lines to gpg itself and is unchanged. A line that is a name, or a name with
  an address (`Bob <bob@example.com>`), is still handed to gpg as written
  and matches every key whose user ID contains it: name recipients by
  fingerprint (scan finding ANT-2026-989BJN2S).
- A signing key exported for pass in `PASSWORD_STORE_SIGNING_KEY` now counts
  when no signing key is set in QtPass. QtPass removed the variable from the
  environment of every pass it ran whenever its own field was empty, which
  turned pass's check of the recipient list's signature off, and checked
  nothing itself, so someone who could push to a shared store could add
  their key to a list unnoticed. The exported key is now used by pass, by
  QtPass's own checks, and to sign a new store's list. Lost convenience:
  while the variable is exported, signature checks cannot be turned off in
  QtPass (scan finding ANT-2026-3RLKFIL7).
- A store folder typed in the first-run wizard or in Settings now opens as
  the profile it belongs to, with that profile's signing key. It kept the
  profile that was active before, so a signed profile's store typed under a
  profile without a signing key was opened with every recipient-list
  signature check off, and someone who could push to it could add their key
  to its list unnoticed. Of several profiles on one folder, the active one
  is kept, else one with a signing key is taken. Whether two existing
  folders are the same is left to the file system, so a store typed in
  another case still counts where case is ignored; other paths compare
  without case on Windows and macOS. Not covered: a folder inside or above a
  signed profile's store (a signed list names the folder it was written for,
  so a store inside it cannot use that key) (scan finding
  ANT-2026-499FI4VU).
- An entry or folder whose name starts with `:` is now handled as part of
  the store. Qt takes such a name for a built-in resource path and left it
  out of the store's path, so QtPass checked the store root's recipient
  list while `pass` wrote under `<store>/:team`, saved an edit of `:name`
  into its working directory, and could move such an entry out of the store.
  Someone who can push to a shared store could use it to get edits encrypted
  to an old signed list. Every place that puts a name into the store now
  joins it the same way, and such entries are no longer hidden from the
  tree and the search or refused as unreadable (scan finding
  ANT-2026-70DZK0Q9).
- A save whose gpg could not even be started is reported as failed again,
  with Git on. The commit queued behind it ran before the start failure was
  delivered, so the save was judged by the commit alone: with a pushed
  `.gitattributes` making that commit find a change, QtPass closed the edit
  dialog as saved and recorded an "Edit for" commit while the entry kept its
  old password. Someone who can push to a shared store could arrange both (a
  `.gpg-id` line too long to pass to gpg does it on Linux). A command that
  cannot start is now reported before the next one starts, as every other
  failure already was (scan finding ANT-2026-6ZWVCC4I).
- Re-encrypting a folder now asks before it hands an entry copied in from
  elsewhere to the folder's recipients. Re-encryption decrypted every
  entry in the folder and encrypted it to the folder's list, whoever could
  read it before. Someone on one folder's list who can push to a shared
  store could copy an entry from a folder they cannot read into theirs, and
  the next Users save or "Re-encrypt all" there gave them its plaintext. An
  entry that would become readable by someone on the list who cannot read
  it now, and whom you did not just add in Users, is now left as it is and
  named with who would gain it, and QtPass asks whether to re-encrypt it;
  a yes holds for the entry's bytes as shown. If a recipient you removed
  still reads such an entry, the automatic push waits. Removing a recipient,
  adding one in Users, and what you move or copy in yourself work as
  before; "Re-encrypt all" after editing `.gpg-id` by hand asks for the
  entries the new names would gain. Native backend. As SECURITY.md now says,
  this stops a plain copy: an entry planted before you add someone still
  looks like the folder's own, and one crafted to name a reader it does not
  have still passes (scan finding ANT-2026-SEN4VBBB).
- Saving over an entry now asks first when its folder's recipients include
  someone who cannot read it yet, and the tree shows a folder's name as it
  is. With signed recipient lists, someone on the store's top list who can
  push to a shared store could delete a sub-folder's signed list and rename
  the folder to `admins.gpg`: the tree showed it as `admins`, the refusal to
  fall back to the parent's list looked the folder up by its old path, and
  the next edit of an entry there was encrypted to the top list, them
  included, without a word. Now the tree drops `.gpg` from entry names only,
  and an edit that would give an entry new readers names them and asks.
  Since the recipient IDs inside an entry can be written by the same person,
  QtPass also remembers, outside the store, which entry paths this device
  saved (a store's entries count from the first time this version sees it):
  with signed lists, an edit of an entry at a path never saved here, in a
  folder that takes a parent's list, is asked about, naming everyone it
  would be encrypted to. So is a new entry in such a folder when the folder
  holds entries but none this device saved or found there (or in a folder
  made below one). Lost convenience: the first edit of an entry a teammate
  created in such a folder asks once, and so does a new entry in a folder a
  teammate made and filled. Native backend; the pass backend is not
  covered (scan finding ANT-2026-VO6BE4T0).
- A recipient key that another key also holds is refused instead of
  encrypted to. gpg looks a `.gpg-id` fingerprint up among subkeys too, and
  anyone can bind another person's public key to their own as a subkey:
  after you imported such an update of a colleague's key, every entry saved
  or re-encrypted for the person the line names went to that colleague
  instead, without a word, and no access to the store was needed. Saving,
  re-encrypting, moving, copying and changing recipients now refuse a key ID
  or fingerprint line (grouped with spaces too) that more than one key
  holds, in the folder's list and in the lists below that are re-encrypted
  to, and name both keys; so does a gpg that cannot list its keyring. The
  Users dialog keeps such a line as written and says so, and "Export my
  public key" refuses to send a key that another key holds. Lost
  convenience: such a folder cannot be saved to until the key that claims
  the other's is deleted. The same goes for a line that one key holds only
  as a subkey, as when the person's own key is not in the keyring at all,
  unless the line ends in `!` (scan finding ANT-2026-ZQIJE21W).
- With the pass backend too, saving a folder's recipients, and moving,
  renaming or copying an entry or folder, now ask before an entry there
  would become readable by someone on its recipient list who cannot read it
  now, and whom the change does not add: a copy someone pushed in from a
  folder you are not on, say. pass re-encrypts every entry itself, so QtPass
  checks before it runs and names those entries; No runs nothing, Yes lets
  pass go on as before. Who reads an entry is judged by the recipient IDs it
  carries, as with the native backend (scan finding ANT-2026-SEN4VBBB).
- The Users dialog ticks only the keys a folder's list actually encrypts to.
  It ticked every key a keyring search found for the list's lines, and that
  search also finds keys that only resemble a recipient: someone whose key
  you imported could add a recipient's address as a user ID of their own
  key, or bind a recipient's key to theirs, and after you imported the
  update, pressing OK without looking added their key to the folder. The
  ticks now come from a test encryption to the list, as gpg's `-r` resolves
  it, without looking keys up over the network; other matches are listed
  unticked. When gpg cannot encrypt to the list as a whole (one line names
  a key that is gone or no longer valid, as after someone left), up to ten
  lines are tried one by one, address and name lines first; a line gpg
  cannot encrypt to, or one past those ten, is kept as written (scan
  finding ANT-2026-8Z9SUHAD).
- Copying a folder with the `pass` backend is refused when the folder holds
  a symbolic link. pass copies with `cp -r`, which on macOS and the BSDs
  follows a link inside the folder: someone who can push to a shared store
  could put a link to a file in your home folder there, and copying the
  folder copied that file into the store, where the next push shared it.
  Refused on every system, so it no longer depends on which `cp` pass
  finds; remove the link first. Moving the folder is unaffected.
- The edit dialog no longer puts the stored text back over what you typed.
  When an entry was decrypted a second time while its edit dialog was open
  (Edit pressed again while the first decrypt was slow, or a second
  `qtpass` launch), the dialog filled its fields again, and OK then saved
  the old password as if it were the change. Someone who can write to a
  shared store could slow a decrypt down to make that likely. Once the
  entry is loaded, a later decrypt of it no longer refills the dialog; a
  newer version that arrives while you edit is not shown there (scan
  finding ANT-2026-0RSLK0IT).
- A signing key that was revoked and has also expired no longer vouches for
  a recipient list when `gpg.conf` sets `trust-model always`. Under that
  model gpg skipped the check that reports the revocation and called the
  signature merely expired, which counts. Someone holding such a leaked key
  who can write to a shared store could sign a list naming their own key.
  QtPass now verifies `.gpg-id` signatures with `--trust-model=pgp`, which
  changes no verdict on the signature itself (scan finding
  ANT-2026-762RKXO4).
- Move, copy and rename with the `pass` backend are now checked where pass
  puts the item, not under the name as QtPass spelled it. pass moves an
  entry or folder into a folder of the destination's name (a link to one
  too), appends `.gpg` to a new name, and takes an entry beside a folder of
  the same name; QtPass checked a folder renamed to `name.gpg` under that
  name and handed pass `name`. Someone who can push to a shared store could
  plant names that made a rename or drag carry entries out of the store
  through a link. A move or copy onto something that already exists where
  pass would write is now refused too: dropping an entry on a folder that
  holds one of that name, renaming onto a taken name, or copying a folder
  where a folder of its name is already there. That last one used to merge
  the two, writing through any link in the folder already there; rename one
  first (scan finding ANT-2026-3KTRAFFH).
- A signing key set in Settings for the profile in use now takes effect on
  OK. It was saved with the profile but only applied when switching
  profiles, so the `.gpg-id` signature checks stayed off until then (scan
  finding ANT-2026-9HYDKS8N).
- Re-encryption no longer writes a leftover backup through a link. When an
  interrupted run left `<entry>.gpg.reencrypt.bak` and no `<entry>.gpg`,
  the next run put the backup back with Qt's rename, which follows a link
  under that name. Someone who can push to a shared store could push a
  dangling link there and have QtPass create a file outside the store. The
  backup now goes back by a rename of the name itself (scan finding
  ANT-2026-C9L3KHDU).
- **Add password** on a folder that is, or lies behind, a symbolic link is
  refused, as Users and re-encryption already refuse it. The new-entry
  dialog opened with the store root selected, so the entry was saved there
  and encrypted to the root's recipients. Someone who can push to a shared
  store could plant such a link and read the new entry (scan finding
  ANT-2026-CSMGGZLE).
- An entry saved or edited with the native backend and Git is committed
  even when the store's `.gitignore` matches it. Someone who can push to a
  shared store could push a rule such as `*.gpg`; the entry then stayed an
  ignored, uncommitted file, which a later pull could delete. QtPass now
  stages the files it writes with `git add -f` (scan finding
  ANT-2026-L2LXMCPM).
- "Export my public key" no longer saves through a symbolic link. Someone who
  can push to a shared store could push a link under the name the dialog
  proposes (the key's fingerprint) into a store folder; saving there wrote
  the key to the file the link points to, outside the store. QtPass now
  refuses a link at the chosen name (scan finding ANT-2026-T5AWA17S).
- With the pass backend, saving an entry whose name holds a line break is
  refused. `pass` finds the folder with `$(dirname ...)`, which drops a
  trailing line feed, so for a folder named `Finance` plus a line feed it
  encrypted to the recipients of `Finance`, not of the folder QtPass checked.
  Someone who can push to a shared store could push such a folder beside a
  real one (scan finding ANT-2026-8GVC0RW0).
- The first-run wizard ticks only keys you trust ultimately, which GnuPG gives
  the keys made on this machine. A colleague's key can be among your secret
  keys, for example after importing a key file they sent; certified, it was
  ticked by default, and every new entry was then encrypted to them too. Other
  valid keys are still listed; tick them by hand, as you now also do for a key
  of your own imported from another machine unless you gave it ultimate trust
  (scan finding ANT-2026-SYHZRWC3).
- Git no longer reads the config of a repository pushed into the store.
  Someone who can push to a shared store could push a folder laid out as a
  bare repository, with a config that names a command (`core.fsmonitor`);
  saving an entry in that folder ran it. QtPass now sets
  `safe.bareRepository=explicit` for the Git it runs in a store and while
  setting one up, and for the Git that `pass` runs. Git older than 2.38
  ignores the setting (scan finding ANT-2026-HJOPH9D4).
- A pushed `.gitattributes` can no longer make Git rewrite encrypted
  entries. Someone who can push to a shared store could add a line such as
  `*.gpg text`; Git then changed the ciphertext on commit or checkout, and
  the entry no longer decrypted while the save looked fine. QtPass now pins
  `*.gpg`, `.gpg-id` and `.gpg-id.sig` as byte-for-byte in the repository's
  `info/attributes`, which outranks the pushed file. That is the store's own
  repository, the shared one when the store is a Git worktree, or, with
  "Use a Git repository in a folder above the store" on, that repository,
  where the lines name only the store's folder (scan finding
  ANT-2026-JWPWADT4).
- The pass backend ends the options with `--` before an entry's path. An
  entry name that begins with `-` was read as an option to `pass show`, `rm`,
  `mv` and `cp`. Someone who can push to a shared store could push an entry
  named `--` beside a `.gpg` link at the store root; showing it decrypted
  the file the link points to outside the store (scan finding
  ANT-2026-BQMURTO3).
- A signed Git commit or tag is no longer accepted as a signed `.gpg-id`.
  Git signs a commit the same way a `.gpg-id` is signed, so with signed
  commits someone who can push to a shared store, but has no key, could
  push one of QtPass's own signed commits as `.gpg-id` with its signature;
  its lines then became recipients (scan finding ANT-2026-NOWX23I7).
- Re-encryption no longer lets a pushed file write a file of its own. QtPass
  asked gpg for an entry's keys without a command, so gpg guessed one, and a
  `.gpg` file holding OpenPGP data that is not encrypted was saved under its
  name without `.gpg`, also through a link. Someone who can push to a shared
  store could use that to overwrite a file outside it. gpg is now told to
  decrypt and only list the keys (scan finding ANT-2026-YG619YO8).
- Saving a new entry no longer shows the selected entry again. After
  **Add password**, QtPass decrypted the entry that was selected before
  and, with **Always copy**, put that entry's password on the clipboard. A
  save now shows only the entry it wrote, when that entry is selected
  (scan finding ANT-2026-1299KSWS)
- The content search results follow the display settings. With **Hide
  password** a match in the password, in a secret field, in a field the
  template marks, or in any field with **Hide every field**, shows the
  field's name but not its value. A line that holds a one-time password
  secret is never shown. They used to show every matching line as it is,
  unless all content was hidden (scan finding ANT-2026-OI3FLBKH)
- With the `pass` backend, **OK** in the Users dialog and a move or copy
  are refused when the folder `pass` would re-encrypt holds something named
  like a password that is no regular file, such as a named pipe. `pass`
  hands every `*.gpg` to `gpg`, which waits forever on a pipe nobody writes
  to, and every later command waited behind it until QtPass was restarted.
  Someone who can write to a shared store could stop QtPass this way. The
  message names the file to remove (scan finding ANT-2026-CVBBG0AR)
- The Users dialog ticks the key a recipient list line names by a subkey
  fingerprint or key ID, or by a user ID other than the one shown. Such a
  line was listed as a ticked "Key not found in keyring" row once ten lines
  before it needed a gpg lookup, so unticking the key left the line, and
  its subkey, in the list. A line in an unusual form (a keygrip, a
  fingerprint written with spaces) still needs a lookup each; past ten of
  them, a line is listed unticked as "Not looked up in keyring", and **OK**
  leaves it out unless you tick it (scan finding ANT-2026-G4QELVPH)
- With the `pass` backend, QtPass no longer runs `pass` with a recipient
  list that `pass` reads differently from the Users dialog, also without a
  signing key. A byte-order mark, a NUL byte, invalid UTF-8, Windows line
  ends, a no-break space or other unusual whitespace, a line starting with a
  dash, or a last line without a line feed made `pass` encrypt to
  recipients the dialog did not show, or drop the last one. The dialog now
  names the problem, and **OK** writes the list anew; see the FAQ (scan
  finding ANT-2026-HLUF95NP)
- Import key takes one public key at a time. gpg imports every key in the
  pasted block, private keys too, while QtPass named only the first one, so
  a key appended to a colleague's export entered the keyring unmentioned. A
  block that holds more than one key or a private key is now refused before
  anything is imported; import such a block key by key, or with
  `gpg --import`. The dialog no longer reads `gpg.conf` either, so its
  options cannot make the check and the import see different keys (scan
  finding ANT-2026-5UOLGWA7)
- With the `pass` backend, QtPass no longer runs `pass` where the walk to a
  folder's recipient list meets a `.gpg-id` that is a link, also without a
  signing key. `pass` followed the link and encrypted to the recipients it
  points to, while the Users dialog showed the parent folder's list. A
  shared list linked into several folders no longer works; see the FAQ. A
  folder that holds a name that is not valid UTF-8 is not moved or copied
  either, as with a signing key: what is behind that name cannot be checked
  (scan finding ANT-2026-BSUT09L8)
- With a signing key, a sub-folder removed together with its signed list is
  still asked of the generation record. Putting an entry back under the old
  name, with either backend, used to encrypt it to the parent folder's list,
  because the check started at the nearest folder that still exists; it is
  now refused as for a removed list (scan finding ANT-2026-AIP59ME1)
- Saving the recipients of a store this device knows by no store ID yet no
  longer takes the ID over from a signed list that the store refuses (a
  rollback or a conflict). Such a list may be another store's, signed with
  the same key and copied in; with its ID, the list saved next would have
  been accepted as a newer list of that other store. The store now gets an
  ID of its own. Nor does a store take, at first sight, an ID this device
  already knows another store by: such a list was accepted when its
  generation raised no alarm, and the ID then went into every list saved
  there. It is refused now, and opening the store asks "Same password
  store?" when such a list verifies: Yes when you moved or copied the
  store yourself, No when you did not. Lost convenience: a store you move to another folder, or clone
  a second time, asks once (scan finding ANT-2026-4AYR1AE5)
- The check that the signing key's secret key is available reads gpg's key
  records instead of searching its whole output for the fingerprint, which
  a user ID crafted by a key's owner could contain. It now also accepts a
  signing subkey configured by its own fingerprint, and a primary key one of
  whose subkeys signs, and refuses a key that cannot sign, is revoked or
  expired, or whose secret part is only a stub (scan finding
  ANT-2026-IGZWV58C)
- A new profile or the first-run wizard with a signing key checks that its
  secret key is available before writing the store's recipient list, as
  saving recipients in Users already did. Without it the list was written,
  took the next generation and was then removed again unsigned, leaving
  this device's record one ahead: the store's genuine signed list was then
  refused as a rollback (scan finding ANT-2026-RLSEQWKO)
- With the `pass` backend, a new entry named by the full path of its file
  in the store was saved below the store's top under that whole path, for
  the top folder's recipients instead of its own folder's. Add password now
  turns such a name into one relative to the store, and the `pass` backend
  hands `pass insert` a store-relative name (scan finding
  ANT-2026-7S4YMHGT)
- With a signing key, a sub-folder list without a generation line (written
  by `pass`, by the `pass` backend or by QtPass before 2.0) that this device
  accepted and that is then deleted is refused, as one with a generation
  already was. Its removal went unnoticed, and new entries in the folder
  were encrypted to the parent folder's recipients without a message (scan
  finding ANT-2026-SKPKV41U)
- A signed `.gpg-id` is bound to its store, not only to its folder: a
  third signed comment line, `# QtPass-GpgId-Store: <id>`, names the store,
  each device remembers the ID it first saw per store (in
  `QtPass-gpgid-stores.json`, which an older QtPass sharing the generation
  record leaves alone), and a list of
  another store signed with the same key and copied in at the same folder
  is refused, however high its generation, before the Users dialog could
  preselect it as a rollback. `pass` reads the line as a comment
  ([#2050](https://github.com/IJHack/QtPass/issues/2050)).
- When the store's own repository is pinned (a parent path holding `:`),
  its owner is checked each time Git runs on Unix, not only when the store
  is set up: a `.git` that appeared later and is another user's is refused
  then, for queued, blocking and re-encryption Git calls alike. On Windows
  (`;`) the pin does not repeat Git's SID-based owner check
  ([#2089](https://github.com/IJHack/QtPass/issues/2089)).
- A pinned store another user owns gets Git again when `safe.directory`
  trusts it, as Git itself would: read from system, global and command-line
  configuration only (never the repository's own), as `*`, the store's
  path or a parent's path followed by `/*`, an empty entry forgetting the
  ones before it ([#2094](https://github.com/IJHack/QtPass/issues/2094)).
- An entry saved into, or moved to, a folder that does not exist yet was
  encrypted to the store root's recipients, not to those of the nearest
  folder above it with a list of its own, as `pass` finds them: the lookup
  of the recipient list started in the missing folder and stopped there.
  It starts at the nearest folder that exists now, with either backend.
- With the `pass` backend and a signing key, an older signed `.gpg-id` put
  back, one signed for another folder, or a sub-folder whose own list was
  replaced by a link was accepted: `pass` checks the signature, not
  QtPass's generation and folder lines. QtPass now runs the native
  backend's checks before it has `pass` insert, move or copy, or save a
  folder's recipients (`pass init`, which re-encrypts what is under it):
  for a folder, the lists inside it are checked too, hidden entries
  included, and every list in an existing destination folder, which
  `pass` re-encrypts whole. It refuses as that backend does
  ([#2077](https://github.com/IJHack/QtPass/issues/2077)).
- The profile settings warn when two profiles for different stores sign
  with the same key: a recipient list signed for one of them is accepted in
  the other, since its folder line names a folder of a store, not the
  store. One key counts once however it is written: its fingerprint, a
  subkey's fingerprint or a key ID. A warning, not an error: Settings can
  still be saved ([#2050](https://github.com/IJHack/QtPass/issues/2050)).
- In native Git mode, a store whose parent folder's path holds `:` (`;` on
  Windows) was not kept out of a repository above it with "use a parent
  repository" off: Git splits its ceiling list on that character. Git is
  then pointed at the store's own repository, and without one finds none.
  The `pass` backend's Git steps are `pass`'s own, which sets the same
  ceiling and has the same limit
  ([#2076](https://github.com/IJHack/QtPass/issues/2076)).
- `pass` cannot be kept to the store that way: with a `:` anywhere in the
  store's path and no repository of its own, it adds and commits every
  change to a repository in a folder above it, also with QtPass's Git
  off. Settings now says so under the `pass` options, for the active
  store and each profile's, with the repository it would use
  ([#2094](https://github.com/IJHack/QtPass/issues/2094)).
- Re-encrypting with the `pass` backend active used the recipients and
  signing key of the profile QtPass had last re-encrypted under, not the
  current one: the native backend that does it was not refreshed on a
  profile switch. It takes the current profile's settings now.
- A signed recipient list is not written for a folder whose name holds a
  line break: the name would have ended the folder line, and what followed
  would have been read, and signed, as a recipient. Nor for one with
  another control character (a tab, DEL), whose list could not be read
  back.
- A new profile's recipient dialog preselects nothing: the folder had no
  list when it was chosen, and one that appeared meanwhile was read under
  the active profile's signing policy, not the new one's.
- A decrypt that arrives after the selection was cleared (or the profile
  switched) no longer shows the entry.
- Bounded and non-blocking reads where store content or a pasted value
  could cost QtPass: an OTP configuration over 4096 characters is refused
  before it is parsed; content search keeps at most 200 characters of a
  matching line, around the match and never half a surrogate pair; a
  `.gpg-id.sig` must be a regular file of at most 64 KiB before `gpg` is
  given it (a FIFO blocked QtPass); a key file is opened without blocking
  on a FIFO; and the key generator refuses a name or passphrase with a
  line break, which would have become a batch directive.
- An entry that decompresses into millions of lines no longer exhausts
  memory below the 64 MiB plaintext limit. Showing one read every line into
  a list of its own (gigabytes for an entry of newlines) and made a row of
  widgets for every field; it is now read line by line and takes at most
  1000 fields, the rest staying text, and shows at most 10000 lines of text
  (also with "Display as is"), saying how many more there are. The editor
  does not open an entry longer than that, and Ctrl+C takes the first line
  without splitting the rest. Content search takes at most 100 matching
  lines from one entry and 10000 in all, and says when it stopped.
- Names from the store are shown as plain text. An entry's path, its field
  names and the `.templates` field names went into labels, and paths into
  message boxes (deleting, moving, errors from the backend), that Qt reads
  as rich text when they look like it, so a shared store's other writers
  could name one `<img src="/dev/zero">` and have QtPass read that file
  without end when it was shown.
- Deleting an entry named with glob characters (`a*.gpg`) removes that
  entry only. Git read the name as a pattern, so `git rm -f` removed every
  tracked entry that matched; `GIT_LITERAL_PATHSPECS` now makes Git take
  every path QtPass, or `pass` run by QtPass, hands it as it is.
- New folder: a name like `link/../x` was checked as the store's `x` but
  created beside the target of the link `link`, outside the store. The
  checked path is now the one created.
- QtPass reads a `.gpg-id` only as a regular file and only up to 1 MiB,
  before its signature is checked: a FIFO under that name blocked QtPass,
  and a sparse file of gigabytes was read whole. (With the `pass` backend,
  `pass` reads the list for its own operations.) The Users dialog says so
  when the list cannot be read, instead of showing it as empty. Importing a
  key reads at most 16 MiB of a regular file.
- Re-encryption checks the folder again after its `git pull`: a pulled
  commit that made it a link sent recovery of an interrupted run to rename
  and remove files where the link pointed.
- Generating a key: a `%no-protection` line in the expert template followed
  by a NUL character was missed by the passphrase check but read by `gpg`,
  which then made an unprotected key despite the passphrase given.
- A recipient list signed by a revoked signing key no longer verifies. gpg
  reports such a signature as `REVKEYSIG` but still prints `VALIDSIG` and
  succeeds, and QtPass read only the latter, so a signing key revoked after
  it leaked still vouched for a `.gpg-id` planted in a shared store, as long
  as it stayed configured. A signature by an expired key still counts, as
  gpg calls it good and `pass` accepts it.
- Git stays inside the store, as with `pass`. A store that is not a Git
  repository itself but lies inside one (a dotfiles repository in the home
  folder, say) was taken for part of it: with Git enabled, QtPass committed
  entries to that repository, and pushed it. `GIT_CEILING_DIRECTORIES` now
  stops Git at the store's parent in the Git processes QtPass runs (not in
  QtPass's own environment, which a file manager or terminal it opens
  inherits), and an inherited `GIT_DIR`, `GIT_WORK_TREE` (and the rest of
  that family) no longer sends QtPass's commits elsewhere. A store kept
  inside a larger repository on purpose can opt back in under Settings ▸
  Git.
- What QtPass creates in the store is the user's alone: the `git`, `gpg`
  and `pass` processes it runs get umask 077, or `PASSWORD_STORE_UMASK` when
  that is set, as `pass` sets for itself, and folders QtPass makes in the
  store get the same mode. Entries were written owner-only already, but a
  new folder and what Git writes under `.git` (the history of every entry)
  took the session's umask, often 022, so other local users could list the
  store and read its history. QtPass's own umask is left alone, so a browser
  or file manager it opens is not affected.
- With a signing key, the Users dialog preselects only a recipient list that
  verifies. It read the list as it was on disk, and OK writes and signs the
  selection, so an unsigned edit planted in a shared store (a member
  appended, the signature left as it was) became a genuinely signed list
  with one click. A list that does not verify preselects nothing and the
  dialog says why; so does one that verifies but was written for another
  folder, is malformed, or cannot be judged for want of a record, and so does
  a headerless one (`pass`, or QtPass before 2.0, wrote it) once a generation
  was accepted for the folder, since without a folder line it may be any
  folder's old pair; a verified list bound to the folder that the generation
  record calls older is the one exception, it is authentic, preselected with
  the reason shown for review; without a signing key the list is taken as it
  is, as before. On the way, asking for a folder's own recipient list with
  the separator the tree appends had answered with the parent's since #1857;
  it answers with the folder's again [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Rollback detection for signed `.gpg-id` files: a signature proved the
  recipient list authentic, not current and not placed, so whoever can write
  to a shared store could put back an older, genuinely signed list that
  still named a member since removed, or copy such a pair into a folder that
  never had a list, and every later encryption there would include them
  again. A list QtPass writes for a store with a signing key now starts with
  `# QtPass-GpgId-Generation: N` and `# QtPass-GpgId-Folder: <folder>`
  (comments to `pass` 1.7.4+ and QtPass 1.8+, covered by the signature);
  per list, the highest generation accepted or written on this device is
  remembered, written through before it counts, and a signed list with a
  lower generation, or written for another folder (also after the folder was
  moved or renamed), is refused with a message that says what happened and
  how a signing-key holder gets through: saving the recipients again. Without
  that record nothing is established: a record that cannot be read or
  written refuses every signed list and every save, rather than counting as
  "never seen". A malformed or duplicated header line makes a signed list
  unusable rather than generation 0, and the counter cannot leave the
  grammar. Stores without a signing key get plain lists, as before. Limits,
  in SECURITY.md: detection needs a device that has seen the newer list; two
  devices can both produce the same next generation, which Git sorts out;
  a list written by `pass` carries no generation [#1842](https://github.com/IJHack/QtPass/issues/1842)
- The same generation is the same list only if the bytes are: the record
  keeps a SHA-256 of the exact bytes it accepted or wrote next to the
  generation, and a signed list of the remembered generation with other
  bytes is refused as a conflict (nothing encrypted, nothing preselected)
  rather than taken for the list this device knows. That is what the device
  that wrote one of two racing generation-19 lists sees when Git brings it
  the other, and what a swap between two authentic lists of one generation
  looks like; a signing-key holder gets through by checking the recipients
  and saving. Headerless lists (`pass` writes one for every change) are
  generation 0 and not pinned. The writer records its bytes right after
  writing them. The record itself is a JSON file of QtPass's own next to the
  settings now (`QtPass-gpgid-generations.json`), read afresh and locked
  between processes for every transaction, where it used to be a QSettings
  store: cached per process, and on Windows a registry key that the lock
  would have taken for a folder. A record from an earlier 2.0 development
  build is not carried over; the device starts as one that has not seen the
  store
- A link inside the store is not part of it, at every operation and not
  only in the walks: show, edit, add, move, copy and re-key refuse an entry
  or folder that is, or lies behind, a symbolic link or NTFS junction,
  before `gpg`, `pass` or `git` is asked anything, with both backends; deleting
  a link removes the link and nothing behind it. A linked `.gpg-id` is not
  a folder's recipient list (the parent's applies, a linked root list reads
  as missing), and a linked `.gpg-id` or `.gpg-id.sig` is never handed to
  `gpg --verify`. Re-keying a folder refuses a link planted under its
  `.gpg-id` or `.gpg-id.sig` name (QSaveFile, `pass init` and `gpg --output`
  all write through one), a copy onto a folder refuses a link under the
  resulting filename, and a linked folder is unlinked by QtPass itself
  rather than handed to `pass rm -rf` or `git rm -rf`, which would empty the
  target or fail on the trailing separator. A refused operation releases the
  interface like any failed one. With the `pass` backend, Search no longer
  runs `pass grep`, whose `find -L` follows a link out of the store and
  decrypts what it finds there; both backends use the same native search
  over real files now, with the same pattern semantics. A shared store's co-writer can make
  `git pull` create such links; SECURITY.md now says what QtPass does with
  them and that the configured store root itself may be a link [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Adding or editing an entry encrypted to the entry's own path: `gpg`
  opened `Bank.gpg` for output after QtPass had checked that the name was
  not a link, and a co-writer of the store who made it one in between (the
  race the link checks cannot close) had the ciphertext written through to
  the file the link pointed at, corrupting it. `gpg` now writes into a
  directory of QtPass's own outside the store, and the bytes go into the
  store through a file created next to the entry and the operating
  system's rename, which replaces the entry under the name as an entry,
  a planted link included, and never writes through one (QFile::rename
  would have: its fallback copies). Adding over an entry that exists, or
  that appears while `gpg` runs, is refused (it used to be `gpg` refusing),
  and a failed placement cancels the Git steps queued behind it. Entries
  are written with mode 0600, as `pass` writes them. The `pass` backend
  keeps `pass insert`'s behaviour, as SECURITY.md says
  ([#1842](https://github.com/IJHack/QtPass/issues/1842))
- Copying an entry read the source by name after checking that the name
  was not a link, so a co-writer of the store who made it one in between
  had the bytes of any file this user can read copied into the store, and
  committed, before re-encryption could notice. The source is opened as the
  regular file it is at that moment (`O_NOFOLLOW`; on Windows the reparse
  point itself), a link or a special file under the name is refused, and
  the copy goes into place through a staged file and the operating
  system's rename, as an added entry does; an unforced copy replaces
  nothing that appeared under the name since the check. The copy is
  owner-only whatever the source's mode, as `pass cp` under its umask
  makes it ([#1842](https://github.com/IJHack/QtPass/issues/1842))
- The recipient list and its signature were the last writes of entries,
  lists and signatures that opened a store path by name after the link
  check: `.gpg-id` through `QSaveFile` (which resolves a link at open, from
  the Users dialog, a new profile and a new folder seeded with its parent's
  list) and `.gpg-id.sig` by `gpg --detach-sign` in place, with `gpg`
  reading the list back by name to sign it, so a co-writer of the store who
  swapped the list in between would have had the user's key vouch for
  theirs. `gpg` now signs the bytes QtPass just wrote, fed on its standard
  input, into a directory of QtPass's own, and both files go into the store
  through a staged sibling, flushed to disk, and the operating system's
  rename, like entries do
  ([#1842](https://github.com/IJHack/QtPass/issues/1842))
- On Windows the link check behind that compared paths with case, so an
  entry named in the other case than the store root ("c:/store/..." for a
  root "C:/Store") skipped the walk up to the root and a link on the way
  went unseen; names compare as the file system does now, as
  `Pass::getGpgIdPath()` already did
- A new profile's `.gpg-id` is written the way the Users dialog writes one:
  to a temporary in the same folder, owner-only, renamed into place whole,
  so an interrupted first run leaves no half list for the signing step or a
  later start to take for the recipients. And the lookup of the `.gpg-id`
  that governs a file treats "inside the store" as a path boundary: a
  sibling folder whose name merely begins with the store's is outside it [#1842](https://github.com/IJHack/QtPass/issues/1842)
- CI: the Flatpak build container, which runs privileged on every pull
  request, is pinned by image digest instead of a mutable tag; the Doxygen
  archive the documentation job downloads (from GitHub or the doxygen.nl
  mirror) must match a recorded SHA-256 before it is unpacked and run; and
  the documentation workflow builds and tests with a read-only token,
  handing the result to a separate deploy job that alone holds
  `contents: write` and runs nothing from the repository [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Generating a GPG key without a passphrase is an explicit choice: the
  key-generation dialog's OK stays off with empty passphrase fields until a
  passphrase is typed twice or "No passphrase: store the private key
  unprotected" is ticked, which clears and disables the fields. Two empty
  fields used to produce an unprotected key without a word [#1842](https://github.com/IJHack/QtPass/issues/1842)
- The executor test suite runs on Windows CI too; it had been left out of
  the Windows build since 2018, so the WSL command parser, the bundled-binary
  lookup and the gpgconf resolution were never exercised where they matter
  [#1842](https://github.com/IJHack/QtPass/issues/1842)
- A signed `.gpg-id` is verified and parsed from the same bytes: the
  signature check used to run on the path and the recipient list was read
  from the file afterwards, so anyone able to write to the store in between
  could choose the recipients a new or re-encrypted entry was encrypted to.
  `gpg --verify` now gets the data on stdin, and the re-encryption run
  remembers the verified list per `.gpg-id` [#1842](https://github.com/IJHack/QtPass/issues/1842)
- `.gpg-id` and `.gpg-id.sig` land in one commit, and when that commit fails
  the re-encryption does not start; before, the signature followed in a
  second commit (or not at all) and the store was re-encrypted to a list the
  repository did not have [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Re-encryption stops when the automatic pull before it left unmerged files,
  instead of committing on top of a half-merged store; a pull that only failed
  to reach the remote still continues with the local store [#1842](https://github.com/IJHack/QtPass/issues/1842)
- `.gpg-id` is written atomically and a failed write stops the operation;
  a full disk used to leave a truncated recipient list that was then signed
  and encrypted to [#1842](https://github.com/IJHack/QtPass/issues/1842)
- The profile form only accepts full key fingerprints (40 or 64 hexadecimal
  characters) as signing key, which is what `pass` compares against gpg's
  VALIDSIG; a short key ID would sign but never verify [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Process output reaches the generic listeners (the process output panel)
  by allow list: a process kind that nobody has classified stays silent,
  where it used to be broadcast until someone remembered to exclude it. The
  comment had claimed the opposite of what the code did [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Re-encryption treats only regular files as entries: a symlinked `.gpg` is
  skipped (and counted in a status message) rather than followed, a symlinked
  directory is not descended into, and a symlink found under a backup's name
  is reported instead of renamed into place, where the run would have
  decrypted and rewritten whatever it pointed to [#1842](https://github.com/IJHack/QtPass/issues/1842)
- NTFS junctions get the same treatment as symlinks: Qt does not report a
  junction as a link, so `QDir::NoSymLinks` let one through and a recursive
  listing walked into it. Every walk over the store (re-encryption and its
  leftover recovery, the native search, the first-run entry count, the files
  staged by a fresh `git init`, the folder list of a new entry, the check
  before a folder is deleted) now visits real, visible directories only, in
  name order, and reports what it left out: a linked folder, or a link or
  special file under an entry's name. Deleting a folder without Git no
  longer goes through `QDir::removeRecursively()`, which walked into a
  junction on Windows and, given the trailing separator the tree uses to
  name a folder, into a symlinked folder anywhere, and emptied the target.
  A folder picked in the tree that is a link is refused for re-encryption
  and recipient changes, and deleting one removes the link only. The
  configured store root itself may still be a link: that is the user's
  setup, not something found inside the store [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Re-encryption no longer has `gpg` write into the store: it encrypts into
  a directory of QtPass's own outside the store (1.8.x used a fixed
  `<file>.reencrypt.tmp` next to the entry that anyone able to write to the
  store could pre-create), the new ciphertext is decrypted and compared
  there, and the entry is replaced through the same staged file and single
  rename as an added entry, so the two-rename swap through
  `<file>.reencrypt.bak` is gone. When an entry cannot be replaced it keeps
  its old ciphertext, and the run's one summary lists it with the reason (a
  folder that cannot be written fails every entry in it the same way, not
  one dialog each). Before a run, leftovers of an interrupted one are dealt
  with — a stale temporary older than an hour is removed (a younger one may
  be another QtPass's write in flight on a shared store), a 1.8.x backup
  whose original is missing is restored, one next to a present original is
  reported and left for the user to decide [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Every staged write checks, after its rename, that the object under the
  name is the very file it wrote (opened without following, compared by
  device and inode): a file swapped under the temporary's name in the window
  before the rename — a hard link to something of the user's, a regular file
  to every check by name — is reported instead of taken for the entry, and
  left where it is for the user to look at (on FAT and exFAT, whose file IDs
  a rename moves and which have no hard links, the write stands). Without
  replacing, the new name
  is made with `linkat(2)` rather than `link(2)`, which on macOS and
  the BSDs follows a symlink planted under the temporary's name and would
  have made the entry a second name for its target [#1842](https://github.com/IJHack/QtPass/issues/1842).
  Where the filesystem has no hard links (FAT and exFAT, some FUSE mounts)
  an exclusive rename takes over (`renameat2` on Linux, `renamex_np` on
  macOS), and where there is none either, the name is checked and then
  renamed; before, a new entry could not be added to such a store
- The debug log redacts the values of `--passphrase` and friends and
  `otpauth://` URIs should they ever appear in a command line; a `.gpg-id`
  that is not valid UTF-8 is refused rather than verified as something else,
  and gpg's VALIDSIG line is understood with 64-character fingerprints too [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Every GitHub Action in every workflow is pinned to a commit, with the
  version as a comment for Dependabot; the build, CodeQL, docs, lint, REUSE
  and publiccode workflows still referenced tags, which a compromised
  upstream can move [#1842](https://github.com/IJHack/QtPass/issues/1842)
- Every path handed to `git` or `gpg` as a positional argument comes after
  `--`, so a name starting with a dash can never be read as an option; the
  paths QtPass builds are absolute today, this makes the rule explicit [#1842](https://github.com/IJHack/QtPass/issues/1842)
- A key's fingerprint is only taken from gpg's `fpr` record when it is
  shaped like one (40 or 64 hexadecimal characters) [#1842](https://github.com/IJHack/QtPass/issues/1842)
- WSL commands run through `wsl --exec` instead of the distribution's login
  shell, so entry paths, `.gpg-id` recipients and commit messages are no
  longer word-split or `$()`-expanded [#1686](https://github.com/IJHack/QtPass/pull/1686)
- One definition of "a WSL command": `wsl` or `wsl.exe` in any case, bare or
  as a path, with wsl.exe options such as `-d Debian` or `-u me` before the
  program, is parsed in one place and always started through `--exec` with
  those options kept: process start, `wslpath` translation, the gpgconf
  lookup, the validity probes. On Windows a bare launcher is started as
  `wsl`; elsewhere (QtPass inside WSL) it is started as written. Before, `wsl.exe gpg` was accepted by the
  gpgconf lookup but never started at all, and a `-d` option ran nothing.
  Anything that is not exactly one program (`wsl sh -c …`) is not a WSL
  command and is started as written, which fails visibly rather than
  reaching a shell [#1842](https://github.com/IJHack/QtPass/issues/1842)
- The key-generation dialog keeps the passphrase out of the always-visible
  batch template; it is spliced in only when the key is generated, and batch
  keywords are matched the way gpg does [#1687](https://github.com/IJHack/QtPass/pull/1687), [#1694](https://github.com/IJHack/QtPass/pull/1694)
- The re-encryption backup commit only stages tracked files, so a stray
  plaintext export or editor swap file in the store is no longer committed
  and auto-pushed [#1685](https://github.com/IJHack/QtPass/pull/1685)
- New folders never get an unsigned `.gpg-id` when a signing key is
  configured [#1695](https://github.com/IJHack/QtPass/pull/1695)
- The Users dialog for a folder without a `.gpg-id` (first-run wizard, new
  profile) came up with every key in the keyring preselected, because an
  empty recipient list made `gpg --list-keys` return all of them. Nothing is
  preselected now
- A copied password carries the KDE password hint on FreeBSD and OpenBSD
  too, as it did on Linux, so Klipper, CopyQ and cliphist keep it out of
  their history [#2038](https://github.com/IJHack/QtPass/pull/2038)
- Decrypting an entry cannot fill QtPass's memory any more: gpg stops at
  64 MiB of plaintext (`--max-output`, also for the `pass` backend through
  `PASSWORD_STORE_GPG_OPTS`). An OpenPGP message is compressed, so a small
  entry in a shared store could expand to gigabytes when shown, searched or
  re-encrypted
- `.templates` and `.default_template` are read only as the regular files
  they claim to be, and only up to 64 KiB: a link to a device that never
  ends (`/dev/zero`) made QtPass read forever on the GUI thread
- An `otpauth://` line is never split into a field, also not when the
  template lists `otpauth`: without its scheme the value no longer counted
  as a shared secret and was shown, seed and all
- Text selected and copied from a shown entry (Ctrl+C, the context menu, a
  drag, or the X11 selection) carries the same "secret" hints as a copy
  button's, so clipboard history leaves it out, and is cleared with the rest
  when autoclear runs
- The same for a hidden password shown with the eye button: copied out of
  its field it carries the hints and is cleared by autoclear, where it went
  out as plain text before
- And in the password editor: what is copied or cut out of the password,
  the fields or the notes (Ctrl+C, Ctrl+X, the context menu, or the X11
  selection) carries the hints and is cleared by autoclear
- With the `pass` backend in WSL, the signing key reaches `pass`, so it
  checks `.gpg-id.sig` there as well; see the upgrade notes

### Changed

- The bundled icons are one set. Sixteen line drawings on one grid replace
  icons added in four rounds since 2016, which no longer matched each
  other. They are drawn in the palette's button text colour each time they
  are painted (`ThemedIcon`), so they read on light and dark themes and
  follow a switch while QtPass runs. Delete is a waste bin instead of a
  cross. It and the warning are the two icons with a colour of their own:
  the red of error messages, now a single `SignalColor`. The copy button
  confirms with a check mark; it used to flash the add-password icon. An
  icon theme that has the icon still wins, so little changes on KDE
- The settings dialog has fewer controls for the same choices. Clipboard and
  panel autoclear are one number each, where 0 reads "Never", instead of a
  checkbox next to a number. "Use template" and "Show all fields templated"
  are one choice: off, the template's fields, or the template's fields and
  every `key: value` line (all fields only ever applied with templating on).
  "Show menu bar" and "Show process output" moved out of the dialog to the
  Settings menu, where both are toggles; the stored settings are unchanged
- Workflow files are named after their workflows (`build-and-test.yml`,
  `lint.yml`, `documentation.yml`, `publiccode.yml`; `ccpp.yml`,
  `linter.yml`, `docs.yml` and `publiccode-yml-validation.yml` were the
  old names), and job names no longer repeat the workflow's: a check reads
  "Build and test / Ubuntu (Qt 6.8)", "Build and test / FreeBSD 14 (Qt 6)",
  "Lint / Super-linter", "REUSE / Check compliance", "CodeQL / Analyze
  (cpp)", "Documentation / Build, with code coverage", "Release installers
  / Windows installer". The build jobs are named after the platform, not
  the runner image; `freebsd.yml` and `openbsd.yml` are gone, their jobs
  are in `build-and-test.yml`. The required checks are the new names
- CI builds and runs the test suites on OpenBSD 7.9 (Qt 6, `qmake-qt6`,
  `gmake`) in a VM, next to the FreeBSD job, so the `security/qtpass` port
  has a build to point at before a release; both BSD jobs live in the
  "Build and test" workflow with the Ubuntu, Windows and macOS ones, behind
  the same change detection (a pull request that touches nothing that
  builds skips them), and can be started by hand
- CI workflow and job names follow one scheme: the workflow says what it is
  for (Build and test, Lint, Documentation, Release installers, CodeQL,
  Flatpak, FreeBSD, REUSE, publiccode.yml) and every job says what it does
  and where ("Build and test on ubuntu-latest (Qt 6.8)", "Lint codebase",
  "Build Windows installer"), the way the FreeBSD job already did, so the
  check list on a pull request reads without decoding job IDs
- Adding a password is one dialog: the folder (picked from the store's
  folders, the tree's current one preselected) and the name sit above the
  password and fields, and OK stays off while the name is empty, taken,
  a folder, or would land outside the store. The separate "New file" prompt
  is gone; a name like `work/vpn` still creates the folder it needs
- The first start is a wizard: Programs (GnuPG required, pass and Git
  optional, with the autodetected paths filled in), Your key (the secret keys
  gpg has, with a "Generate a new key pair" button; tick the ones a new store
  should be encrypted to), Password store (an existing store is used as it
  is, an empty or missing folder is created and initialised on Finish) and a
  summary with the day-one preferences. It replaces the chain of message
  boxes that ran before the full configuration dialog, which sent people who
  declined "Create password-store?" into a loop and put the whole Settings
  dialog in front of them on the first launch
- The Profiles tab is a list with a form instead of a three-column table: pick
  a profile on the left, edit its name, store path (with a folder picker),
  signing key and its own Git flags on the right. The Git flags used to be
  edited through the global checkboxes on the Settings tab for whichever row
  was selected; now they sit with the profile. A profile without a name or
  path, or with a name another profile uses, keeps OK disabled and is marked
  in the list (a duplicate name used to overwrite the other profile silently)
- The `QtPass` glue object no longer reaches into the main window (it used to
  call eighteen of its methods and wire the backends to its slots); it emits
  `outputReady`, `operationFinished`, `statusMessage`, `pushRequested` and
  `entryInserted` and the window connects to them. The first-run configuration
  loop and the fresh-start state live in the window, the settings migration in
  `QtPass::init()`, which finally has a test suite (`tst_qtpass`)
- `ImitatePass` sheds two helpers: `NativeGrep` (the threaded decrypt-and-match
  search) and `GpgIdSigner` (secret-key check, detached signing and VALIDSIG
  verification of `.gpg-id`, now also used by the profile initialisation
  instead of its own copy), and holds its `simpleTransaction` as a member
  instead of inheriting it. `GpgIdSigner` gets a test suite driven by a
  scripted gpg
- The AppStream metainfo installs as `org.qtpass.QtPass.metainfo.xml`, the
  filename the spec derives from the component ID, instead of
  `qtpass.appdata.xml`. Packagers: the RPM spec follows; the Flatpak manifest
  drops `rename-appdata-file` with the first 2.0 tag
- Icon: the hairline where the shackle's straight legs met the arc is gone
  (the arc now overlaps the legs instead of butting against them); PNG, ICO
  and ICNS regenerated from the SVG
- `pass mv`/`pass cp` to a destination named `x.gpg` that did not exist yet
  produced `x.gpg.gpg`: the `.gpg` suffix was only stripped when the
  destination already existed
- A menu bar: File (add password/folder, edit, delete, quit), Store (users,
  pull, push, OTP), Settings (configuration, Ctrl+,) and Help (FAQ with F1,
  About QtPass, About Qt). Until now Push, Pull, Users and Config existed only
  as toolbar icons and there was no About at all; on macOS the standard
  application menu (Preferences, About, Quit) now appears because Qt builds
  it from the menu roles. The bar is off by default so the window stays as
  bare as it was: Alt shows it while it is used (a lone tap leaves it up
  until Alt is tapped again or Escape), and Ctrl+M, Settings ▸ Show menu bar
  or the tray menu turn it on for good (not on macOS, where the bar is the
  system's); the choice is remembered
- Double-clicking a field in the password panel opens the entry for editing,
  as double-clicking it in the tree does
- Push and Pull are gone from the toolbar and the Store menu while Git is
  off, instead of sitting there greyed out; they are back the moment Git is
  enabled
- Ctrl+Q quits. It used to close the window, which with "hide on close"
  meant hiding to the tray; that is Ctrl+W (File ▸ Close window) now, in
  line with KeePassXC, Telegram and the KDE, GNOME and macOS guidelines,
  where Ctrl+Q/Cmd+Q always ends the application. The window close button
  and Alt+F4 behave as before ([#1788](https://github.com/IJHack/QtPass/issues/1788))
- The process output console keeps the indentation of what Git and pass
  print (rich text used to collapse the leading spaces the code carefully
  preserved)
- Debug output goes through one `qtpass` logging category instead of
  `#ifdef QT_DEBUG` blocks around a `dbg()` macro. Release builds keep it
  compiled in; `QT_LOGGING_RULES="qtpass.debug=true"` turns it on, so a user
  can attach a trace to a bug report without a debug build (see the FAQ)
- The search box matches its words literally, in order, with anything in
  between ("work mail" finds work/acme/mail); it used to be a regular
  expression, so a typed `[` or `(` silently switched filtering off
- `pass init` for a folder is given the folder relative to the store only
  when the folder is inside the store; a directory whose name merely started
  with the store's was handed a mangled path
- The key import dialog says what an import means: the key is in your
  keyring, its owner is still yours to verify
- SECURITY.md spells out the threat model: a cloned store's Git hooks run
  with your rights, path checks catch mistakes rather than a hostile local
  writer, what is and is not logged
- The manual page describes the current program (it dated from 2015 and
  still advertised WebDAV): arguments as search text and the single
  instance, the Qt options, `GNUPGHOME`, `SSH_AUTH_SOCK` and
  `QT_LOGGING_RULES`, the settings and store locations
- User-interface strings use sentence case throughout ("Export public key",
  "Password length:", "OTP code", "Rename folder to:", …); the handful that
  still capitalised Every Word were separate strings for translators, who get
  the existing translations carried over
- The configuration dialog is a sidebar of pages instead of four tabs with a
  long scrolling first one: General (window and tray, extensions),
  Clipboard, Display (the content panel), Passwords (generation and
  template), Git, Programs and Profiles. Every setting keeps its place in the settings file
- The settings pages read top to bottom: one column per group, with the
  options that depend on another (tray, pwgen, Git) indented under it; group
  titles lose their colons; Autodetect sits next to the program choice; the
  toolbar says "Settings" like the menu (the menu item is "Configure
  QtPass…"); "Hide content" and "Hide password" say why they are off without
  a clipboard mode; wording fixes ("Show tray icon", "Show QR codes
  (qrencode)", "Source code", lower-case program names)
- An OTP configuration that gives no code says why, in the OTP row, in the
  edit dialog's warning and when copying a code: a counter-based (HOTP)
  link, an algorithm QtPass does not support, an `otpauth://` link it
  cannot read, something that is not a TOTP secret (such as an
  `otpauth-migration://` export), or a missing secret. It said only "No OTP
  code found in this password entry" or "Invalid OTP secret"
- The API docs no longer load Mermaid from a CDN (`MERMAID_RENDER_MODE = CLI`,
  nothing used it and the site's Content Security Policy blocked it), the docs
  job builds with Doxygen 1.18.0 and replaces `docs/` on `gh-pages` instead of
  leaving pages for removed sources behind

### Bugfixes

- The OTP countdown looks the same on every platform: a bar that gets
  shorter, with the seconds beside it. On Windows 11 it showed the number
  and no bar, on macOS a bar without the number, and with the Breeze style
  a bar too short to read. QtPass now paints it from the palette, so it follows
  the accent colour and a light or dark theme, and it keeps its colour
  while another window has the focus
- On Windows and macOS every toolbar and entry button shows its bundled
  icon. Qt answered most icon names there from the platform's symbol font
  (a wrench for Edit, a laptop or a gear for Settings, a delete that was
  not red) and left the rest to the bundled drawings, so two kinds of icon
  stood side by side. Where an icon theme is active, as on KDE, its icons
  still win
- The warning in the OTP field of the entry dialog shows where the icon
  theme has no warning icon. It asked the icon theme alone, so on GNOME it
  drew nothing
- The show/hide password, QR code and open-link buttons are visible on a
  dark theme without an icon theme (GNOME, Windows, macOS). Their bundled
  icons were black and nothing recoloured them, so the eye next to a
  password was black on near-black
- Generate reports a pwgen that runs and prints nothing. Only a pwgen that
  did not start or exited with an error was reported; one that exited 0 with
  no output left the field as it was, and OK then saved an empty password,
  or on an edit the old one (scan finding ANT-2026-XSIWQDME).
- Deleting a folder that Git holds nothing of works with Git on, in the
  native backend. A folder just made and still empty, or one with only files
  that were never committed, stayed in the tree: QtPass asked `git rm` to
  remove it, and Git knows no such path. Such a folder is now removed as it
  is without Git, and no commit is made
  ([#181](https://github.com/IJHack/QtPass/issues/181)).
- "Use Git" in Settings follows the Git field, as "Use pwgen" follows the
  pwgen field: a typed path or Autodetect makes it a choice, an emptied field
  switches Git off, and a cancelled file dialog changes nothing (it switched
  Git off before). Git that was on comes back on when you replace the path by
  hand.
- "Use pwgen" in Settings can be switched off again. With a pwgen program
  set, the checkbox opened ticked but greyed out, so the character set of
  QtPass's own generator stayed out of reach until you switched the backend
  to pass and back. The checkbox now follows the pwgen field: Autodetect and a
  typed path make it a choice, an emptied field switches pwgen off, and a
  cancelled file dialog changes nothing.
- An action picked from a store tree menu now runs on the entry the menu was
  opened on. On macOS the tree passed the selection on to the next row when a
  folder was removed meanwhile (a pull, or another program), and the menu
  stayed open: Delete or Rename then acted on that entry. When the entry is
  gone, the action does nothing and the status bar says so.
- Switching to a profile with its own Git settings no longer changes the Git
  page. The profile's "Use Git", "Automatically push" and "Automatically
  pull" replaced the Git page's values for good, so every profile without
  Git settings of its own then ran with them: a store you push by hand had
  each save pushed, or saves stopped being committed. OK in Settings did the
  same while such a profile was active. The profile's values now apply only
  while it is active (scan finding ANT-2026-VB865RAT).
- On Windows, another user on the same computer can no longer catch what
  a launch of QtPass hands to the copy already open. The name QtPass uses
  to reach that copy is visible machine-wide there, so another session
  could take it first: a launch then sent its search text there and quit
  without a window. QtPass now checks that the copy it reaches runs as
  you, and otherwise opens its own window.
- On Windows, entries that a cloud provider such as OneDrive keeps online
  only are read again. QtPass refused every file marked as a reparse
  point, so content search skipped such an entry and re-encryption
  reported it as unreadable. It now lets the provider fetch the content,
  while a link or junction under the name is still refused.
- Recipient lists and their signatures are read without following a link
  in any folder on the way down from the store, as entries already were.
  A folder that an update from Git turned into a link between a check and
  the read could otherwise lead QtPass to another folder's list, or one
  outside the store, when it encrypted or checked a signature.
- The panel that shows command output keeps only its last 64 KiB: older
  output is removed from the front, a paragraph at a time, while the newest
  message is always shown whole. Each message was added to everything
  shown before and the whole was laid out again, so a long session of Git
  and gpg output grew it, and the time each new message took, without
  limit (scan ANT-2026-VQGRD45V).
- A command that writes without end to its error output can no longer use
  up memory. gpg writes a line for every packet it rejects and Git one for
  every ref, so an entry or a repository someone else made could fill
  gigabytes, all of it kept and then shown. QtPass now reads that output
  while the command runs and keeps its first and last 32 KiB, with a note
  of how much was left out; output nobody uses is not kept at all (scan
  ANT-2026-VQGRD45V).
- Checking a `.gpg-id.sig` can no longer freeze QtPass for minutes. gpg
  checked every signature in the file, each against the key it names, and
  someone who can write to the store could fill 64 KiB with signatures by a
  key built to be slow. A `.gpg-id.sig` larger than 4 KiB is now refused
  (one by a 16384-bit key, armored, is about 3 KiB), gpg stops at the first
  bad signature, and it checks a copy of the bytes QtPass read, so nothing
  put under the name afterwards, such as a pipe that never ends, reaches it
  (scan ANT-2026-XQUAU1HG).
- Another user on the same computer can no longer keep QtPass from
  starting. The names QtPass uses to find a running copy of itself were
  built from the login name alone and, on Linux and BSD, sat in the shared
  temporary folder, so another account could create them first: a launch
  then exited without a window, or hung. The socket and a lockfile now sit
  in a folder only you can open (`XDG_RUNTIME_DIR`), and the shared memory
  is gone. If there is no such folder, each launch opens its own window
  instead of handing over to the one already open
  (scan ANT-2026-1JUBRKLZ).
- **Rename folder** and **Rename password** no longer move an entry out of
  the store when the new name goes through a linked folder and back with
  `..` (for example `handbook/../team-old`, with `handbook` a link another
  writer put in the store). The check judged the name as text, but the
  rename followed the link first. Without `pass`, move and copy now clean
  the name before they check it, so the entry lands where the check said
  (scan ANT-2026-MVI4DGGO).
- Content search reads each entry itself, without following a link, and
  hands it to gpg on stdin. It listed the entries once when it began and
  then gave gpg their names, so an entry or folder that an update from Git
  turned into a link during a long search was decrypted through that link,
  and a matching line from a file outside the store showed among the
  results. Every folder on the way down from the store is opened without
  following a link as well (on Windows, held so it cannot be swapped), and
  re-encryption reads entries the same way (scan ANT-2026-5W0UHRED).
- The users dialog no longer writes back an old recipient list. When the
  folder's list changed while the dialog was open (an update from Git that
  ran on, a sync), OK wrote the list as it was read plus your change, so
  someone just removed became a recipient again. OK now says the list
  changed: close the dialog and open it again to see the new one. The list
  is compared once more right before it is written, and with `pass` the
  save waits until no other operation is running. Without `pass`, saving
  recipients also waits for a running update, as it already did with
  `pass` (scan ANT-2026-W7W7B1M9).
- **Import key** refuses a file or clipboard text with a line longer than
  1024 characters or more lines than a 16 MiB key file holds, before it
  shows it. A 2 MiB file of one long line froze QtPass for minutes, and one
  of line breaks only took gigabytes, before gpg ever saw them (scan
  ANT-2026-8KAWLSYI).
- Key generation refuses a pasted name, email or passphrase with a Unicode
  line or paragraph separator. The name field shows one as a space, but the
  batch handed to gpg read it as a line break, so pasted text could add gpg
  directives such as `%pubring` with a file of its choosing, which gpg then
  overwrote (scan ANT-2026-7HDPIZ0N).
- Key generation no longer stores the new key without a passphrase when the
  pasted name holds half of an emoji. The passphrase was then added after
  gpg had already created the key. Such a name or passphrase is now refused
  (scan ANT-2026-NBW31RDB).
- The **Process output** panel keeps only the last 1000 lines of a command's
  output before it shows them, instead of laying out every line first. A
  Git host that answered a push with 100,000 lines froze the window for
  about 13 seconds (scan ANT-2026-WIB6OLKY).
- With **Autoclear panel** on, content search results get a deadline of
  their own. A Pull or Push while they were listed stopped the only timer,
  so the decrypted lines stayed on screen until you left the search; and
  results listed while an entry was shown gave that entry a second full
  period (scan ANT-2026-1F53Q7VX).
- The first-run wizard offers the secret keys gpg lists even when one key
  holds something gpg cannot handle, such as a subkey of an unknown
  algorithm. gpg then exits with an error after a complete listing, and
  the wizard said "no secret key yet" and could not finish. It now shows
  what gpg reported, also when the listing failed altogether (scan
  ANT-2026-S38OMDEL).
- The Users dialog lists the keyring in that case too. It said "Could not
  fetch list of available GPG keys" and did not open, so one such key in
  the keyring kept you from changing who can read a folder. A search for
  named keys that gpg ends with an error still gives nothing (scan
  ANT-2026-S38OMDEL).
- The first-run wizard keeps the backend and Git choices you saved. It
  also opens again when the store lost its recipient list, and then ticked
  **Use pass** whenever `pass` was found and **Use Git** for any repository,
  so Next and Finish switched them on without a word. It now suggests them
  only on a fresh install (scan ANT-2026-N5FC0OF0).
- The edit dialog no longer cuts a password or field longer than 32767
  characters, such as a key file kept as one line of base64. Such a line was
  loaded and pasted shortened, without a word, and saved shortened over the
  entry, even when only the notes changed. A line now holds up to 1 MiB of
  characters. The edit dialog does not open an entry with a longer line, as
  it already did for one with too many lines, so nothing is cut: edit such
  an entry with `pass edit` (scan ANT-2026-0OJ00WWX).
- Pressing OK in the edit dialog without changing the notes keeps them as
  the entry held them. The editor turns a carriage return, a Windows line
  end, U+2028, U+2029 or U+FDD0 into a plain line break, so such notes were
  rewritten on every save, even when only the password changed (scan
  ANT-2026-S22NOKXC).
- The users dialog lists a key under its first user ID with the best
  validity, not always under its primary one. A key you certified could
  otherwise be shown as valid under a name its owner added later and nobody
  certified (scan ANT-2026-I8UP2BUX).
- Leaving the field name editor with Enter, Esc or Tab puts the keyboard
  focus on that field's value. It used to land on the password with all of
  it selected, so the next keys replaced the password unseen (scan
  ANT-2026-KMM0IZJ2).
- After a failed save in the edit dialog, Enter tries the save again. The
  keyboard focus was left on Cancel, so the next Enter closed the dialog
  without a question and dropped the typed password (scan
  ANT-2026-FJJBL9H5).
- A double-click on the shown entry's fields edits that entry. It used to
  edit the tree's highlighted row, which the arrow keys or a right-click can
  move without showing it: the new password then overwrote the other entry,
  encrypted to that folder's recipients (scan ANT-2026-GVHYU5T1).
- QtPass now keeps the full fingerprint of OpenPGP v5 (LibrePGP) and v6
  (RFC 9580) keys, whose key ID is the head of the fingerprint rather than
  the tail; `.gpg-id` entries that use a key ID still match.
- Saves, deletes, moves, copies and re-encryption are refused while the
  store's Git repository is in the middle of a rebase, merge, cherry-pick or
  revert (a pull that stopped in a conflict). QtPass used to keep committing
  into the unfinished operation without a word: a save landed on a detached
  HEAD that `git rebase --abort` then dropped, and a re-encryption concluded a
  stopped merge in favour of the local copy and, with automatic push on,
  pushed it over a colleague's change. Every store-changing operation now
  checks the repository first and, when one is in progress, says so and leaves
  the store untouched (the entry dialog keeps what was typed). Finish or abort
  the operation with Git first. Nothing is refused when Git is off, the store
  is not a repository, or Git gives no answer; a HEAD detached by hand is
  still accepted. A conflict a still-running Update (Git pull) is about to
  cause is covered too: a save re-checks after it encrypts, re-encryption
  re-checks before its backup commit, and a delete, move or copy (and anything
  on the `pass` backend) is refused while the pull is still in flight.
  Re-encryption also refuses a store with unmerged files and no operation in
  progress, as a `git stash pop` that conflicted leaves it, instead of
  committing the conflict markers as its backup.
- One line in a folder's `.gpg-id` that `gpg` cannot read as a key search
  (a bare `0x`, a mistyped key ID, a fingerprint one digit short) no longer
  makes the Users dialog open with none of the folder's real recipients
  ticked. `gpg` aborts the single listing call over all lines, so none
  resolved; the dialog now falls back to a per-line lookup and ticks the
  keys the readable lines name, reporting only the unreadable line as
  missing. Pressing OK then keeps the recipients instead of writing the bad
  line alone over the list and dropping everyone on re-encryption.
- The Users dialog's search lists keys whose user ID contains a `/`
  ("ACME A/S", "(dev/ops)"). It used filename matching, where `*` and `?`
  stop at a slash, so such a key dropped out of the search and stayed ticked
  unseen when someone was removed by unticking the rows their name brought
  up. Broken since 1.4.0.
- Add password and Add folder refuse a name with a part that starts with a
  dot. The tree hides such names, as `pass ls` does, so the entry or folder
  was made but never listed.
- Add password and Add folder refuse a place behind a symbolic link or
  junction, as Users, Re-encrypt and Delete already did. Add folder made the
  folder in the link's target, and Add password created the entry's folder
  there before the save was refused.
- Add password accepts a name two or more new folders deep (`a/b/entry`). It
  was refused as "outside the password store", because the check could not
  climb through folders that do not exist yet.
- The password and the field rows of the password dialog drop the line
  breaks of a paste or a drop, and so does a field's new name. A password
  pasted with the line break in front (a selection that began at the end of
  the line above) was saved as an empty first line with the password below:
  Ctrl+C then copied nothing and said it had, and the password showed in the
  text under the fields, also with "Hide password" on.
- Switching the template in Add password, with the Template box or Ctrl+T,
  keeps what was typed into the field rows. A field the new template has goes
  into its row, any other stays a field row of its own. The rows used to be
  rebuilt empty, and with a single template Ctrl+T did nothing but empty
  them; it now leaves them alone.
- Renaming an entry or a folder to a name that starts with a dot is
  refused, as adding one already was. The tree, like `pass ls`, does not
  list such names, so the entry, or the folder with everything in it, was
  gone from QtPass with no way to rename it back there (scan
  ANT-2026-6JZX4S27).
- Add password's folder list stops at 10,000 folders or 1 MiB of folder
  paths. A co-writer's thousands of nested folders, each path thousands of
  characters long, were all walked on every Add password, which froze the
  window. A folder past the limit can still be typed into the name; the
  folder selected in the tree is always in the list (scan
  ANT-2026-A2HE9KJT).
- A command that prints more than 65 MiB on stdout is stopped and fails.
  gpg's plaintext limit (64 MiB) does not count what gpg prints about a
  crafted entry's packets, nor what Git prints, so that output was kept
  however long it was (scan ANT-2026-VQGRD45V).
- A failed save in the password dialog shows the start and end of the
  error, not all of it, as the error boxes do. Git's whole error went on
  the status line, and a pushed `.gitattributes` with thousands of bad
  lines made the dialog as tall as that (scan ANT-2026-J1OLDGTJ).
- A `# secret:` mark in a template hides a field written with a colon in
  its name. `Card: PIN: 4821` is read as the field `Card`, but the mark
  `# secret: Card: PIN` named `Card: PIN`, so the PIN stayed visible. A
  marked name now ends at its first colon, as the field name does (scan
  ANT-2026-L7230TCC).
- With the `pass` backend, a push the remote rejected is reported as the
  failure it is, and so is one that left your commits where they were (the
  remote unreachable, a login refused). `pass git push` ends with exit 0
  whatever Git did, so QtPass took it for done, and after a save the
  entry's refresh cleared Git's error from the output before you could
  read it. A pull that stopped on a conflict, or did not merge the
  remote's changes at all, is reported as failed too, also the one before
  an edit (scan ANT-2026-4PDU903C).
- Enter in the search box opens the entry named exactly as typed: with
  folders sorted first, "bank" opened team/bank. Enter pressed before the
  search delay ran acts on the typed text, not on the tree as the previous
  text filtered it. Search text given on the command line, or handed to a
  running QtPass, is filtered at once and opens only an entry named exactly
  so, as qtpass(1) says; at first start it opened nothing, and from a second
  instance it opened whatever entry came first.
- A search finds entries in folders the tree has not opened yet. A search
  word handed to a running QtPass (`qtpass bank`), given at start, or
  pasted into the search box showed an empty tree, however many entries
  matched: a folder not listed yet was judged by its own name. Typing found
  them only because every key opened one more level of folders. The tree
  now lists the store's folders for a search and filters again as they come
  in.
- An entry opened by its exact name from a second instance no longer leaves
  the tree showing the whole file system ("/" or a drive) instead of the
  store, as it did in builds with Qt 6.8 (the Windows installer and the
  AppImage).
- Down and then Return right after typing in the search box opens an
  entry that matches what you typed. Down moved to the tree before the
  search had run, so Return opened the first entry of the tree as the
  previous text had left it (scan ANT-2026-ROR8PEWK).
- The text of an entry below its fields is shown, and so selected and
  copied, with its whitespace as stored, as `pass show` prints it. Two
  spaces in a row became one and indentation was dropped
  ([#210](https://github.com/IJHack/QtPass/issues/210), broken again since
  1.4.0), and a tab became a space, so a recovery phrase or an indented
  block copied out of QtPass was not the one stored. With "Show the file
  content as-is" that went for the password line too, and a field value lost
  its spacing when it had a link in it. The `git` and `gpg` output shown in
  the same place keeps its columns now as well. Only a run of more than 1000
  spaces is shown shorter.
- Generating a key refuses a passphrase that starts or ends with a space or
  a tab, and says so. `gpg` cuts those off the passphrase it is given, so
  the new key was protected without them and then refused the passphrase as
  typed twice, as if it were wrong.
- Return in the search box only searches. In content search it also opened
  the entry current in the tree, one the user had not asked for (back in
  clear after the panel autoclear hid it, and copied again with "Always
  copy"), also on an empty search box; in the name search it decrypted the
  first hit twice. Return on a content search result opens that result, not
  the entry hidden behind the list.
- While content search results cover the tree, Delete, Edit and OTP are off
  until the tree is back. They acted on the entry current in the hidden
  tree: Edit and OTP decrypted an entry the user was not looking at, and the
  Delete key asked to delete it. Down in the search box now goes into the
  results, not into the hidden tree. Ctrl+C in the results no longer
  decrypts and copies the password of the hidden entry.
- A profile name cannot contain `/` or `\`: Settings keeps OK off and says
  why. A name such as "Work/Client" was saved a level too deep in the
  settings and came back as a profile "Work" without folder or signing key;
  QtPass switched to it, showed the root of the disk, and at the next start
  took the folder it was started from as the store. A profile whose name
  already holds a `\` needs a new name before Settings can be saved.
- Two profile names that differ only in case, such as "Work" and "work",
  count as the same name: Settings keeps OK off. On Windows the settings
  read them as one, so one profile silently replaced the other. Profiles
  saved that way elsewhere need a new name before Settings can be saved
  (see the
  [FAQ](FAQ.md#settings-wont-save-another-profile-already-has-this-name)).
- Emptying the search box leaves no entry current in the tree. The search
  made its first hit current and clearing it kept that, out of sight, so
  Users, Add password and Add folder acted on the hit's folder instead of
  the store: removing a colleague changed a subfolder's recipients and left
  them on the store's own list (scan finding ANT-2026-O7OZF35D)
- Import key reads only gpg's own status lines for the fingerprint it asks
  you to verify. gpg repeats the key's user ID on an earlier line, and a
  user ID containing `[GNUPG:] IMPORT_OK 1 <hex>` named that fingerprint
  instead of the key's own (scan finding ANT-2026-208NMCS0)
- The search lists only entries of the current store. After a profile
  switch it still matched the previous store's entries, which the tree
  keeps loaded, and showed them when nothing in the current store matched;
  Return opened one, and saving it re-encrypted it to the current store's
  recipients (scan finding ANT-2026-0DJ8UWM6)
- A link inside the store is listed by its name in the tree but never
  opened as a folder. A planted `x -> .` was a folder that expanded without
  end, and the search, which expands the whole tree, loaded it level after
  level until QtPass ran out of memory. Delete still removes the link (scan
  finding ANT-2026-A8D6Z9HP)
- A folder holding a file or folder whose name is not valid UTF-8 is no
  longer skipped without a word. Qt leaves such a name out of a listing,
  while `pass`, `find` and Git still see it. With the `pass` backend and a
  signing key, a move or copy over such a folder is refused, because a
  recipient list behind that name would go unchecked while `pass`
  re-encrypts it. Re-encrypting and deleting a folder report it as one that
  could not be read (scan finding ANT-2026-Z3Q1EMNR)
- A signed recipient list is bound to the folder whose name is exactly the
  bytes signed. A list signed for a look-alike folder whose name starts
  with an invisible byte order mark (U+FEFF) was read as signed for the
  folder without it, and a folder line that is not UTF-8 could match a
  folder named with the replacement character. Such a list is now refused
  where it does not belong (scan finding ANT-2026-OYWZA7MO)
- With automatic pulling on, saving recipients in the users dialog no
  longer re-encrypts to a list the pull changed. The pull before the
  re-encryption could merge another change to the same `.gpg-id` cleanly,
  and without a signing key the entries were then encrypted to a key the
  dialog showed unticked. The run now stops before touching any entry and
  asks to check the recipients again (scan finding ANT-2026-Z1A342BL)
- QtPass no longer crashes when a re-encryption's error box appears while
  the progress dialog updates: the dialog was deleted under its own update
  (scan finding ANT-2026-FRSSA71E)
- Quitting while gpg decrypts no longer reads freed memory: the killed
  process's end reached the backend while it was being torn down, and the
  next queued command started (scan finding ANT-2026-WCJM5G0D)
- A click in the store tree or the content search results keeps hold of the
  right entry when a message box appears and the tree reloads meanwhile
  (scan finding ANT-2026-UH1Q6MX7)
- Showing an entry with "Hide password" on no longer freezes the window
  when the store's `.templates` marks thousands of fields secret. Each field
  line of the entry was compared with every marked name; the names are now
  looked up at once (scan finding ANT-2026-Q7ZADQ8F)
- Copying or selecting two huge texts of an entry one after the other no
  longer freezes the window. To merge the steps of a growing selection,
  QtPass asks whether one text contains the other, which took time in the
  product of their lengths; it now asks that in linear time (scan finding
  ANT-2026-RJVIUJLX)
- The users dialog opens at once for a `.gpg-id` that lists thousands of
  recipients no key answers to. Each "[INVALID]" badge made Qt sort every row
  listed so far again; the rows are now sorted once (scan finding
  ANT-2026-6KB4IRXS)
- Typing in the search box no longer freezes the window for seconds per key
  in a store with thousands of folders side by side. The filter rebuilt each
  entry's path by looking its folder up among all its siblings; it now takes
  the path from the entry itself (scan finding ANT-2026-YL6RC1I6)
- Showing an entry no longer freezes the window on a web address whose host
  holds thousands of combining marks. Qt normalises a host in time
  quadratic in such marks; an address whose host and port run past 259
  characters, longer than any real hostname, is now shown as plain text
  without asking Qt (scan finding ANT-2026-IQ1GNHQA)
- A template gives at most 1000 fields, as an entry does. Every field is a
  row in the password dialog, and a store's `.templates` of tens of
  thousands of one-letter lines froze Add password for half a minute (scan
  finding ANT-2026-8WAS09ZR)
- The users dialog no longer hangs on a `.gpg-id` line of thousands of
  characters that no key answers to. The row showed the whole line, which
  Qt shortened on every paint in time quadratic in its tabs and script
  changes; the row now shows its first 256 characters, and saving keeps the
  whole recipient, not the shortened text (scan finding ANT-2026-DAFRPZ0K)
- A search of several words no longer freezes the window on long folder
  names that repeat those words. The words were joined into a pattern that
  tried every repeat again before giving up; each word is now taken at its
  first place after the one before (scan finding ANT-2026-TMKUCXVJ)
- Saving with the `pass` backend no longer stalls the window on an entry a
  co-writer padded to gigabytes. To tell afterwards whether `pass` rewrote
  the entry, QtPass hashed all of it before each save; it now hashes its
  size and first 64 KiB, which a new encryption always changes (scan finding
  ANT-2026-XZKCLIWH)
- The 10 000-line limit on what an entry shows, and on what the edit dialog
  loads, now holds for lines ended by a carriage return, U+2029 or the
  characters Qt uses as frame marks. Qt starts a new block at each of them,
  and an entry of millions froze the window or crashed the edit dialog.
  They show as spaces, and the edit dialog counts them as lines (scan
  finding ANT-2026-PJR4L456)
- An entry with one line of hundreds of thousands of letters no longer
  freezes the window. Qt wraps such a run at word boundaries in time
  quadratic in its length; text with a run of more than 10 000 characters
  without a space now wraps anywhere, in the main window, a field's row and
  the edit dialog's notes (scan finding ANT-2026-0RRSZ1YR)
- With automatic pull on, the pull before an edit stops after 30 seconds.
  It ran on the window's thread with no deadline, so a remote that never
  answered froze QtPass, clipboard autoclear included. Past the deadline
  the status bar says so, and the entry is edited as it is on this device
  (scan finding ANT-2026-OVSRX5SC)
- Setting up recipients for a store without them (first-run wizard,
  Settings › Profiles › Add) no longer freezes on a deep chain of nested
  folders. To count the entries the new list covers, QtPass climbed from
  every entry to the store root again; each folder is now checked once
  (scan finding ANT-2026-R5H0RM6J)
- With the `pass` backend and a signing key, moving or copying into a deep
  chain of nested folders no longer freezes the window. The check for a
  folder's missing signed list climbed from every folder to the store root
  again, one record lookup per level; each folder is now looked up once
  (scan finding ANT-2026-3IEW5YFJ)
- Importing a key stops after 60 seconds. gpg ran on the window's thread
  without a deadline, and a key crafted with many user IDs kept it busy for
  minutes with the window frozen. Past the deadline the dialog says gpg was
  stopped and that part of the key may already be in the keyring (scan
  finding ANT-2026-3JXO7AX0)
- Add password opens at once in a store with thousands of deeply nested
  folders. The folder picker measured every folder path to size the dialog,
  which froze it for half a minute and made it thousands of pixels wide; it
  now keeps a normal width and shows a path longer than 120 characters cut
  in the middle, whole in its tooltip (scan finding ANT-2026-A2HE9KJT)
- Names from the store no longer make windows tens of thousands of pixels
  large. A field name, an entry or folder path or a template name of tens of
  thousands of characters or line breaks sized the main window, the edit
  dialog, the Add folder prompt and the users dialog, and took gigabytes.
  Such names now show on one line of at most 120 characters, cut in the
  middle; renaming a field and picking a template still use the whole name
  (scan finding ANT-2026-MRD4LUFB)
- After deleting a profile in Settings, the form shows the profile the list
  highlights; it showed the one after it, and a signing key typed next was
  saved there (scan finding ANT-2026-RVR8VNTF)
- Autoclear no longer puts back another password manager's secret as plain
  text: content marked as a secret is cleared instead of restored (scan
  finding ANT-2026-T477FT3M)
- Selecting or dragging shown text no longer pushes back autoclear of a
  password copied earlier; the first deadline clears everything QtPass
  copied (scan finding ANT-2026-FKYDSRHQ)
- A copied text that is still in the X11 primary selection stays tracked,
  so autoclear clears it there too, also after the next copy (scan finding
  ANT-2026-4LOQS7PG)
- Copies that skipped the secret hint and the autoclear now go through the
  clipboard manager: Ctrl+Insert (and every other Copy key) on a content
  search result, the field name editor in the password dialog, and "Copy
  Link Location" on a shown entry. The OTP code can no longer be selected:
  its copy button or the OTP action copies it. With "No clipboard" the panel
  has no button, and the OTP action copies it (see the
  [FAQ](FAQ.md#i-cant-select-or-copy-the-otp-code)) (scan findings
  ANT-2026-8O2CHMNT, ANT-2026-8PN56SET, ANT-2026-F6XDGDW8,
  ANT-2026-3BM3VV2Z)
- "Copy Link Location" on a link in a field row now goes through the
  clipboard manager too, with the secret hint and the autoclear. The fix
  above covered the text below the fields only (scan finding
  ANT-2026-F6XDGDW8).
- Clearing the panel, as the autoclear does, also closes the QR code popup
  of the password (scan finding ANT-2026-TCCEFEJA)
- A link in a shown entry reads as the address it opens: only plain ASCII
  URLs become links, and with a link in the text, bidi override and isolate
  controls show as the replacement character, so an override earlier in the
  entry cannot draw the link reversed (scan findings ANT-2026-OVE9IV9D,
  ANT-2026-T20GJXZU)
- A shown password or other secret is never a clickable link: a click on a
  URL-shaped one opened the browser with it. An entry shown as it is
  ("Show the file content as-is") has no links at all, as its text holds the
  password (scan finding ANT-2026-BSMYXPM7)
- Messages in the entry panel ("No OTP code found") no longer become a
  link to a URL of the entry shown before (scan finding ANT-2026-H7P77YAX)
- Names from the store or a key are shown with nothing in them that turns
  the text around them: in message boxes, the users dialog's warnings and
  its list of keys, bidi overrides, control characters and line separators
  show as the replacement character. A folder name could mirror the rest of
  a warning, and a key's user ID could draw a fake fingerprint line (scan
  findings ANT-2026-K2VLSKHG, ANT-2026-L5TYQ24U)
- Git commits QtPass makes take only what they are about: the backup
  before a re-encryption commits the store and nothing outside it (in a
  repository above the store), and a move or copy commits the entry moved
  or copied, not whatever else was staged (scan finding ANT-2026-P6R5B5PK)
- Git's error output in the first-run wizard and Settings is shown as plain
  text: a value quoted from a pushed .gitattributes could put markup and a
  link into the box. Longer such output shows its start and its end in the
  box (Git puts what went wrong last), and all of it under "Show
  Details...", or past 256 KB its start and end there too (scan findings
  ANT-2026-V7X4M2B6, ANT-2026-J1OLDGTJ)
- Settings no longer hangs on a repository whose HEAD or .git is a link to
  a FIFO or a device (scan finding ANT-2026-0KZE41ZD)
- Putting a store under Git (first-run wizard, a new profile) no longer
  hangs on a shared folder: a `.gitattributes` or `.gitignore` that is not a
  regular file, or a Git repository in a sub-folder, is named and Git is not
  run, and `git init` and `git add` are stopped after two minutes (scan
  finding ANT-2026-Z32IO5YF)
- Settings: when setting up a new profile's store fails, the `.gpg-id`
  written before the failure is removed again, as the first-run wizard
  does, so saving the profile again retries the set-up
- With the native backend, re-encryption stops when the pull before it
  failed half-way through updating the store (the branch is still behind
  its upstream): those pulled files were committed as the backup, as the
  user's own. The backup commit also refuses what an earlier pull left
  behind (auto-pull off, or a later pull that went through): a change
  that is a version, or a removal, from the remote's history is not the
  user's (scan finding ANT-2026-K22L035R)
- With the `pass` backend and Git, Users (`pass init`), move and copy are
  refused while the folder holds changes Git has not recorded: pass commits
  the whole folder, so a plaintext file lying in the store, or files a
  failed pull wrote, were committed and pushed with the change. pass commits
  the whole index, so anything staged also stops these and an insert, and
  a move or copy is refused when a file Git ignores only where it is now
  would be committed where it lands. A folder with a Git repository of its
  own is checked in that repository, where pass commits. Files Git ignores
  are otherwise left alone (scan finding ANT-2026-H8BX5YR3). When the
  changes include `.DS_Store`, `Thumbs.db`, `desktop.ini` or `.directory`,
  which Finder, Explorer and Dolphin write by themselves, the message names
  the `.gitignore` lines that keep them out
- With the `pass` backend, an entry Git did not record after an insert,
  Users, move or copy (one a `.gitignore` matches, say) is reported as
  saved but not committed: pass exits 0 whatever Git did, and such an entry
  is not pushed and a pull may overwrite it (scan finding ANT-2026-V9DS85ER)
- With the `pass` backend, the pull before an edit ("Automatically pull")
  pulls the configured store. It ran without the store's settings, so `pass`
  pulled `~/.password-store` instead, and the edit dialog opened on the old
  copy of the entry. A failed pull is now said in the status bar, as with
  the native backend.
- With the native backend, Users writes nothing while a folder's
  `.gpg-id` or `.gpg-id.sig` is something other than a file (a folder of
  that name). The new list was written and the change then stopped: not
  committed, the entries not re-encrypted to it, and nothing said that the
  removal had not taken effect (scan finding ANT-2026-Z2NFWEZT)
- With the native backend, re-encryption also covers entries whose name
  starts with a dot (`.env`) and entries in hidden folders
  (`.aws/credentials`), as `pass init` does. They stayed encrypted to the
  previous recipients, a key just removed among them, while the run
  reported success. Only `.git` and `.extensions` are left out, as pass
  leaves them out. A copy in a sync tool's folder (`.stversions`) that would
  gain a reader is named first, like any other entry. The users dialog now
  also names hidden folders below with a list of their own (scan finding
  ANT-2026-4DLI3Z4U)
- With the native backend, the leftovers of an interrupted re-encryption
  that need a look are listed in one message, at most 15 of them. Each one
  opened its own box inside the one before, so a store with a few thousand
  planted leftovers crashed QtPass (scan finding ANT-2026-D7NRESWW)
- Re-encryption waits for an Update's `pass git pull` too, not only for
  the native backend's own commands, and hands each entry to `gpg` as bytes
  read without following a link. A pull that put a link under an entry's
  name after the run listed it had the file the link points to decrypted
  and re-encrypted for that folder's recipients. Such a name is now skipped
  and named in the summary, also when the target already had the folder's
  recipients (scan finding ANT-2026-C1CUR2X8)
- With the native backend, an entry or folder moved into a folder with
  other recipients is re-encrypted for them, as `pass mv` does: only what
  moved, once the move has run. It stayed readable for the recipients of
  the folder it came from. A rename, or a folder with a `.gpg-id` of its
  own, keeps its recipients and is not re-encrypted. Moving something
  again while an earlier move or its re-encryption has not finished (into
  a folder a queued move creates, or the folder an entry was just moved
  into) is refused until it has (scan finding ANT-2026-04TL734H)
- With the native backend, a move, copy or delete that is refused or fails
  shows its message after the Git commands are queued, not while they are.
  An entry opened while that message was open came back as the output of
  the move, which is not treated as secret: it was printed in the process
  output panel and shown even with "Hide content" on (scan finding
  ANT-2026-R4V358TS)
- Settings do not open while a `gpg`, `git` or `pass` command still runs
  or waits, as the profile box already does. A store changed there meanwhile
  was the one a queued `pass init` from Users re-encrypted, for the
  recipients chosen for the other store. Settings now wait for a slow push
  or a PIN prompt to end (scan finding ANT-2026-QBQ5NZBI)
- With the native backend, a moved entry whose re-encryption is refused at
  its start (an unfinished rebase or merge, say) holds automatic pushes, as
  a run that did not finish does. The push after the move sent the entry
  still encrypted for the recipients it came from. A push by hand still goes
- "Hide on close" and "Start minimized" hide the window only into a tray
  icon. Without one (the tray icon switched off, or a desktop without a
  system tray) closing the window left QtPass running invisibly, with the
  last entry in it and the password on the clipboard, until `qtpass` was
  started again; now the window closes, or starts shown. Switching the
  tray icon off in Settings now also switches both off: they stayed on in
  the settings and came back when the tray icon was turned on elsewhere
  (the first-run wizard).
- With "Automatically push", a push that fails after a save stays on screen
  in red, as one from the Push button does. The refresh of the entry was
  queued behind the push and emptied the output before git's error was
  shown, so the dialog closed as if the save had reached the shared store,
  while it was only committed locally. The refresh now waits for the push
  and runs once it went through. With the `pass` backend a rejected push
  still looks like a success: `pass git push` exits 0 then.
- Without Git (the default), a delete, rename or move that fails on disk
  says so, as `git rm` and `git mv` do with Git on. A folder delete that met
  something it could not remove deleted what it could and left the rest
  without a word; renaming an entry to a name its folder already had did
  nothing, silently. A forced move now replaces the destination in one step:
  when it failed, the destination entry used to be gone already, and a
  forced move of an entry onto its own name deleted it.
- Giving up on a content search stops it: emptying the search box and
  pressing Return, releasing the content search button, switching profile
  or the panel autoclear. The search used to go on decrypting the rest of
  the store with `gpg`, unseen, and drop the result at the end; an entry
  slow to decrypt, or one with a passphrase, kept `gpg` or the passphrase
  prompts going long after.
- For an entry saved with Windows (CRLF) line ends, Ctrl+C and "Always copy"
  put the password on the clipboard without the carriage return, as the
  copy button next to it did, and the edit dialog no longer keeps it in the
  password field, where a character typed at the end landed behind it and
  was saved inside the password. The entry keeps its line ends on save.
- An `OTP:` or `TOTP:` field holding a seed written as an entry's first line
  is a TOTP secret there too: it was shown as the password, copied by Ctrl+C
  and "Always copy", and the entry showed no code. It is now kept off the
  screen and the clipboard, and gives the code, as the same field further
  down always did, also when the seed is grouped with dots or underscores.
  A first line that only starts like one, such as `totp:Secr3t!`, is still
  the password.
- An `otpauth://` URI whose parameter names are written with capitals
  (`Digits=8`, `Period=60`, `Algorithm=SHA256`, `Encoder=steam`) gives the
  code those parameters ask for, and keeps them when the entry is saved. They
  were ignored, so the code used 6 digits, 30 seconds and SHA-1, and an OK
  in the edit dialog wrote those defaults into the entry.
- An OK in the edit dialog writes an untouched `OTP:` line back as it was
  read, as every other untouched line is. An `otpauth://` URI there was
  rewritten into QtPass's own form on each save, which lost the text after
  a `#` (recovery codes, a remark). A value typed or pasted into the field
  is still written as a URI, and what follows its `#` is now kept as
  written.
- An `otpauth://` URI naming a hash function QtPass does not have (such as
  `algorithm=SHA384` or `MD5`) gives no OTP code and marks the field as
  invalid, as an HOTP URI does. It gave the SHA-1 code without a warning,
  and saving the entry wrote it back without its `algorithm`, in 1.8 and the
  2.0 release candidates also when the OTP field was not touched, so other
  clients made SHA-1 codes from it too. Such an entry needs its `algorithm`
  put back from the service's QR code or from Git history. Other spellings
  of the supported ones (`SHA-256`, `HmacSHA256`, `HMACSHA512`) now give
  the right code.
- A URI of another scheme typed or pasted into the OTP field (a Google
  Authenticator export, `otpauth-migration://offline?data=…`, a `steam://`
  value, `zbarimg` output with its `QR-Code:` prefix) is marked as invalid
  and kept as typed. It was taken for a base32 secret made of its leftover
  letters: no warning, a running code that was not the account's, and the
  export saved as that secret, which could not be undone. So is a bare
  secret with other characters than letters, digits, spaces, `-`, `.`, `_`
  and `=` padding (a remark in brackets after it, say), whose code was made
  from the remark's letters too.
- An entry with more than one OTP configuration gives a code from the first
  one that works. An unusable one (an `otpauth-migration://` export, an
  HOTP URI, a value that is not a secret) stood in the way of a working
  `otpauth://totp/` line further down, and the entry gave no code at all.
- An entry whose content is not UTF-8 text (a password typed on a Latin-1
  terminal, a key file stored with `pass insert -m`) keeps its bytes. With
  the native backend, re-encrypting a folder (changing its recipients,
  "Re-encrypt all passwords", copying an entry into it) replaced each such
  byte with U+FFFD in the entries it rewrote, and reported success; on
  either backend an OK in the edit dialog did the same, even with nothing
  changed. Re-encryption now carries the bytes through unchanged, also for
  an entry without a final newline (it gained one) and with `textmode` in
  `gpg.conf`, and the edit dialog does not open such an entry for editing;
  showing and copying it work as before.
- The profile box is disabled while an operation runs, as the other
  controls are, and stays so until `gpg`, `git` or `pass` are done, also
  when the watchdog released the rest of the interface: switching profiles
  then changed the store under queued work, and what still finished (a
  push after a save, say) was handled for the other profile. A content
  search is cancelled by a switch, so no results of the old store are shown
  ([#2071](https://github.com/IJHack/QtPass/issues/2071)).
- An entry that was saved but whose Git commit then failed (a commit that
  could not be signed with `pass.signcommits`, say) said nothing about it:
  a new entry's dialog just closed, and an edited one said "Not saved",
  which was wrong. Both close now, with either backend, and QtPass says
  the entry is saved but not committed, with what was reported. Not when
  `gpg` broke off part-way (`pass`: "Password encryption aborted."), and a
  queued second save of the same entry compares against what the first
  left.
- With the `pass` backend, the content search tooltip said patterns were
  POSIX basic regular expressions (`pass grep`). Both backends search in
  QtPass itself with Perl-compatible ones, so `a\|b` or `\(x\)` looked for
  something else than the tooltip promised; it now says PCRE for both.
- The Users dialog hid a folder's own recipients when their keys were
  expired, revoked or missing from the keyring, unless "Show unusable keys"
  was ticked. They stayed in `.gpg-id` unseen, could not be unticked, and
  made every save in the folder fail. Ticked keys are now always listed with
  their badge; the checkbox only reveals unusable keys to add. A key gpg
  marks expired is badged `[EXPIRED]` rather than `[INVALID]`
- An entry encrypted to a recipient whose key has expired (or was revoked, or
  has no encryption subkey) failed with "recipient GPG key not found or
  invalid … check that it is imported" when QtPass works through `pass`,
  whose gpg reports only "Unusable public key". It now says the key cannot
  be used, lists why that can be (expired, revoked, no encryption subkey, not
  trusted) and points to gpg's own message shown below it
- Saving an entry no longer loses what was typed when it fails. The password
  dialog closed as soon as OK was pressed and gpg ran afterwards, so a missing
  or expired recipient key, an unusable `.gpg-id` or a refused path lost the
  entry. The dialog now stays open until the entry is written, locked and
  showing "Saving…"; on failure the fields come back with the reason.
  Cancel, Esc and closing the window still work while it waits, after asking,
  so a save that never reports (an unanswered PIN prompt) cannot trap you. Enter
  in a field-name editor also no longer saves and closes the whole dialog.
  Giving up one such pending save and starting another no longer lets the
  first one's result close or fail the second dialog: each dialog now waits
  for its own insert's report, and the native backend reports "saved, not
  committed" only for the insert that was really placed
  ([#1944](https://github.com/IJHack/QtPass/issues/1944))
- The autoclear boxes in Settings showed "ver" instead of "Never": the
  layout sized them for "0", because Qt does not tell the layout when the
  special value text changes
- A bare base32 secret typed into the OTP field was never turned into an
  `otpauth://` URI on leaving the field (only a URI was canonicalised): the
  handler that marks the field as typed in was connected as a lambda with
  `Qt::UniqueConnection`, which Qt refuses for a lambda, so since 1.8.0 a
  release build made no connection and a debug build aborted on opening any
  entry with an OTP field. The mark now lives on the field the user typed in,
  so renaming a field away from the OTP role and typing in it leaves the
  field that is the OTP one, and its loaded value, alone; removing the field
  that has the focus rewrites no other field; showing the entry again
  forgets what was typed before it; and destroying a shown dialog no longer
  reaches a slot of the dialog being destroyed, whether an OTP field or a
  field name was being edited. Which field is the OTP one is settled when
  the fields change, not by what is typed into them. Removing a field while
  its name is being edited takes the editor with it
  ([#1903](https://github.com/IJHack/QtPass/pull/1903),
  [#1905](https://github.com/IJHack/QtPass/pull/1905))
- A gpg, Git or pass executable configured as a bare name ("gpg") ran two
  different binaries: the background commands looked for it next to the
  QtPass executable only (and failed unless bundled), the blocking ones
  through `PATH`. One rule now, for both: an absolute path or `wsl …` as
  given, otherwise the copy next to QtPass if there is one, else `PATH`
- A successful key generation in the first-run wizard still ended the wizard:
  the result travelled KeygenDialog → ConfigDialog → MainWindow → QtPass →
  Pass and back through a pointer in the main window, which closed the dialog
  via reject, so `checkSecretKeys()` saw Cancel. The dialog now talks to the
  backend itself, accepts on success, and on failure shows the reason and
  gives the form back instead of vanishing
- Every decrypt result now says which entry it belongs to, and the main
  window, the Ctrl+C copy, the OTP request and the edit dialog each act only
  on the one they asked for. Before, a slower decrypt of an entry the user
  had already left could repaint the pane, be copied to the clipboard or land
  in the edit dialog; a second Ctrl+C while one was in flight was silently
  dropped
- "Automatically push" and "Automatically pull" in the settings did nothing
  since 1.8.0: [#1140](https://github.com/IJHack/QtPass/pull/1140) started
  storing them per profile and stopped writing the global keys that the
  backends and the pull-on-start actually read. Both are saved again, and
  switching profiles now applies that profile's Git flags along with its path
  and signing key
- The main window comes back where it was left. The saved position was
  discarded on every start (stale position/size keys were applied on top of
  the restored geometry, then `main()` re-centred the window on the cursor's
  screen unconditionally), and with "hide on close" nothing was ever saved.
  One `saveGeometry`/`restoreGeometry` round trip now, for the main window
  and the settings, keygen and users dialogs alike; the window is centred only
  when nothing was saved, and not on Wayland, where placement is the
  compositor's. The redundant `pos`, `size`, `maximized` and `dialog/pos|size|maximized`
  settings keys are gone
- The Users dialog claimed "Existing files will not be modified" while OK
  re-encrypts the whole folder; the help text now says so, describes entries
  by weight instead of by "black" text, and explains the `[INVALID]`,
  `[EXPIRED]` and `[PARTIAL]` markers. Expired keys were dark-red text on the
  default background, unreadable on dark themes; they get the same red badge
  as invalid keys
- A gpg, pass or Git process killed by a signal left the password pane blank;
  the pane now says which program crashed
- Right-click ▸ Users on a folder opened the recipients dialog for the folder
  last _left_-clicked instead: the folder was remembered in a member that only
  the left-click handler updated. The dialog now always uses the tree's
  current item, and the first-run wizard opens its recipients dialog itself
  instead of routing through the main window
- The Edit dialog turned every `key: value` line into a label-locked field
  since 1.8.0, also with templates off, so those keys could no longer be
  edited as text ([#1138](https://github.com/IJHack/QtPass/pull/1138) forced "all fields" on for [#132](https://github.com/IJHack/QtPass/issues/132)). Which lines become
  fields follows the settings again: the template's fields when templates are
  on, every `key: value` line only with "Template all fields", closes
  [#1766](https://github.com/IJHack/QtPass/issues/1766)
- "New folder" wrote a zero-byte `.gpg-id`, shadowing the parent recipients
  and breaking every insert in that folder; it is now seeded from the parent
  and staged in Git [#1688](https://github.com/IJHack/QtPass/pull/1688), [#1698](https://github.com/IJHack/QtPass/pull/1698)
- `.gpg-id` recipients gpg would accept (v6 fingerprints, user IDs,
  `=exact` selectors) were dropped silently and then erased on the next
  UsersDialog save; refused lines are now logged instead [#1684](https://github.com/IJHack/QtPass/pull/1684)
- The password pane showed `&amp;`, `&quot;`, `&gt;` for values containing
  `&`, `"`, `>`, and the open-in-browser tooltip did the same for URLs with
  query strings [#1683](https://github.com/IJHack/QtPass/pull/1683), [#1693](https://github.com/IJHack/QtPass/pull/1693)
- Re-encryption after a recipient change runs on a worker thread with a
  cancellable progress dialog and one aggregated error report instead of
  blocking the window and popping one modal per failed file [#1697](https://github.com/IJHack/QtPass/pull/1697)
- "Use Git" with no Git executable configured no longer wedges the command
  queue, and delete/rename/insert fall back to plain filesystem operations
  with a status message instead of silently doing nothing [#1691](https://github.com/IJHack/QtPass/pull/1691)
- Cancelling the first-run wizard quits instead of showing a half-configured
  window, and an accepted-but-invalid configuration re-asks instead of
  starting on a broken store [#1689](https://github.com/IJHack/QtPass/pull/1689), [#1696](https://github.com/IJHack/QtPass/pull/1696)
- Edits typed in the password dialog before the decrypt landed were silently
  discarded or overwritten; the dialog now stays inert until the content is
  in [#1690](https://github.com/IJHack/QtPass/pull/1690)
- The "new folder" and "rename folder" prompts were titled "New file" and
  "Rename file"
- Field templates from `.templates` were switchable only through an
  undocumented Ctrl+T, and the active template was never shown. The password
  dialog now has a Template box naming it, selecting from the box applies it,
  and Ctrl+T (owned by the dialog) still cycles
- Accessibility basics in the settings dialog and the password pane: the
  twelve field labels now point at their fields (`buddy`), the five "…"
  browse buttons and the icon-only copy, QR and show/hide buttons have an
  accessible name and a tooltip, so a screen reader no longer announces
  them as "button"
- Process output ending in a byte that is not valid UTF-8 lost that byte: the
  decoder held it back as the start of a multi-byte sequence. It is decoded
  statelessly now, so a stray Latin-1 character shows up as a replacement
  character instead of disappearing
- A queued command without a working directory of its own ran in whichever
  directory the previous command used
- The settings dialog opened at its layout minimum (659×728) and could not be
  made smaller, so a wide translation pushed OK off a 1280×720 screen. Each
  tab scrolls now, the five wide checkbox rows wrap into two columns, and the
  six bold labels that stood in for section headers are real group boxes
  (same strings, so translations carry over). The "Extensions:" header is no
  longer hidden on Windows, where OTP and content search still live under it
- Deselecting an entry when nothing had been copied flashed "Clipboard
  cleared" in the status bar (the empty tracker matched an empty selection);
  clearing with nothing tracked is silent now
- Adding a profile for a new directory initialised it through the backend
  of the _active_ store: `pass init` nested the new `.gpg-id` inside the
  active store and `git init` ran there. The recipients file, its optional
  signature and the first commit are now written directly into the new
  directory, without touching the active store
  ([#1774](https://github.com/IJHack/QtPass/issues/1774))
- The menu bar (new in 2.0) kept the previous theme after a KDE light/dark
  switch: Breeze paints it and the toolbar from one "header" palette and
  stamps the stale colours back on both, and the 1.8.0 reset
  ([#1669](https://github.com/IJHack/QtPass/pull/1669)) covered the toolbar,
  the only bar there was then. It covers the menu bar now, hidden or shown,
  paints the reset bars in the window colour rather than the lighter button
  colour, judges the stamp by the active colour group whichever window has
  focus, and leaves a header alone until the theme has actually changed, so
  a scheme with a dark header on a light window keeps it
  ([#1868](https://github.com/IJHack/QtPass/issues/1868)). It also works when
  Plasma re-stamps the old header before the window hears of the switch,
  which left both bars and their icons in the old theme, window shown or
  hidden in the tray
- With the native backend and Git, the commit for a changed recipient list
  names `.gpg-id` relative to the store ("Added work/.gpg-id using
  QtPass."), as every other commit names its entry. It gave the local path,
  so the account name and folder layout went into the shared history with
  the push. A copied entry's commit had the same problem
  ([#169](https://github.com/IJHack/QtPass/pull/169) fixed it for the
  other messages). Commits already pushed keep their message: rewriting
  shared history is not worth it for most stores
- The TOTP seed stays off the screen wherever its `otpauth://` URI sits in
  a line: after a list dash, in quotes, behind other text, after a second
  colon (`AWS: backup phone: otpauth://…`), or split at its colon as
  `otpauth: //…`, as the edit dialog of 1.8 to 2.0-rc2 saved it with
  `otpauth` in the template. Only a bare line and the value after the first
  colon were caught, so these showed `secret=` in the main window, also
  with "Hide password" on, and as a field with copy and QR buttons. The
  split `otpauth: //…` form also gives the OTP code again, read as the URI
  without the blanks; the entry is kept as written
- Ctrl+C with text selected in the shown entry (a login, a URL, a note)
  copies that text. It copied the entry's password instead, said "Copied
  to clipboard" and cleared the selection; only the context menu's Copy
  took the selection. With nothing selected, Ctrl+C copies the password as
  before
- Re-encrypting with the native backend fails, naming the folder, when a
  folder in the store cannot be read (no read permission). It looked empty,
  so its entries kept their old recipients, a key just removed among them,
  while QtPass reported "Re-encryption completed" (and pushed, with
  automatic pushing on). Deleting a folder that holds such a folder now
  names it in the question: what is in it is unknown, not absent
- With the `pass` backend, a change of recipients (Users ▸ OK), a move or a
  copy that could not re-encrypt every entry is reported as failed and not
  pushed. `pass` carries on past an entry gpg cannot re-encrypt (a
  recipient without a usable key, a decrypt that failed) and exits 0, so
  QtPass reported success and pushed, with the entries still encrypted to
  the previous recipients, a key just removed among them. QtPass now reads
  gpg's status lines for these commands (`--status-fd 2`), in any
  language
- After a re-encryption that did not finish (an entry that could not be
  re-encrypted, a cancelled or aborted run, both backends), QtPass holds
  automatic pushes of that store until a clean re-encryption covers that
  folder again (Users ▸ OK on it or a folder above it). The recipients
  change is committed locally first, so the next automatic push, after any
  later edit, published it with entries still encrypted to the previous
  recipients. An automatic push asked for while such a run is queued or
  running waits for its outcome. A push by hand still goes; the status bar
  says why an automatic one did not. The hold is not saved: after a
  restart, the next automatic push sends the commit
- With Git run through WSL (`wsl git`), deleting or renaming a folder whose
  name ends in whitespace acts on that folder. The path from `wslpath` was
  trimmed, so "team" followed by a space became its neighbour `team`, and a
  folder named with a single blank became the whole store
- With the native backend and automatic pushing on, Users ▸ OK and a copy
  into a folder push once the re-encryption is done, and only when every
  entry was re-encrypted. They pushed the new `.gpg-id` before the
  re-encryption started, so a run that then failed or was cancelled left
  the remote with the new recipients and entries still encrypted to the
  previous ones; a clean run was pushed twice
- A content search still running when Settings change the store or the
  backend no longer lists its matches for the store now open: accepting
  Settings cancels it, and matches the other backend reports are dropped.
  The old store's entries and decrypted lines were shown, and clicking one
  opened the entry of that name in the new store
- A file another account swaps in under the temporary name while QtPass
  saves an entry is reported, also on ext4: the temporary now stays open
  until the check, so its inode number cannot be given to the swapped-in
  file, which then passed for the entry and the save was reported as done

### Code Quality

- No function in `src/` above cyclomatic complexity 14 (lizard; CodeFactor
  reports none either): the long ones were split where they did several
  jobs, and the process list is one table instead of four switches
  [#1916](https://github.com/IJHack/QtPass/pull/1916), [#1917](https://github.com/IJHack/QtPass/pull/1917), [#1922](https://github.com/IJHack/QtPass/pull/1922), [#1923](https://github.com/IJHack/QtPass/pull/1923), [#1924](https://github.com/IJHack/QtPass/pull/1924)
- Comments say why, once: restated code, history notes and doc blocks in
  `.cpp` files Doxygen never read are gone, about 2,000 lines in `src/`
  [#1920](https://github.com/IJHack/QtPass/pull/1920)
- One staged write (`Util::stageFileReplacing`) for entries, copies,
  `.gpg-id` files and re-encryption
  [#1904](https://github.com/IJHack/QtPass/pull/1904), [#1906](https://github.com/IJHack/QtPass/pull/1906), [#1908](https://github.com/IJHack/QtPass/pull/1908)

### Tests

- libFuzzer targets for the parsers a shared store feeds: entry text
  (`FileContent`), `otpauth://` URIs and base32 (`Totp`), `.gpg-id` headers
  and recipient lines, and `gpg --with-colons` output. They check
  round trips where the API promises one, run under ASan and UBSan, and a
  Fuzz workflow runs them on changes and weekly (`tests/fuzz/`)
- 36 test suites (24 in 1.8.0); line coverage from 78.8% to 92.7% with
  tests for the main window, settings dialog, first-run wizard, tray, backends,
  profile init, single instance and every dialog
  [#1900](https://github.com/IJHack/QtPass/pull/1900), [#1901](https://github.com/IJHack/QtPass/pull/1901), [#1902](https://github.com/IJHack/QtPass/pull/1902)
- Shared test helpers: one no-op `Pass`, one retry macro, one canned gpg
  listing [#1919](https://github.com/IJHack/QtPass/pull/1919)

### Removed

- The dead packaging leftovers: `release-winstore.bat` (Qt 5
  `windeployqt --no-angle`, a hardcoded VS2017 redist path, the Windows Store
  build that never shipped), `release-zip.mak` (pinned to v1.5.1, timestamps against the
  defunct StartSSL), `key_management.bat`, the `WINSTORE` build flag with its
  Store-only GnuPG hint, and the `debian/` ignore rules for a directory that
  no longer exists. `scripts/release-mac.sh` builds the DMG with `create-dmg`
  like the release workflow, so `appdmg.json` and the pandoc RTF step are gone
- Qt 5 support. QtPass 2.x requires Qt 6.8 or newer; `qmake` refuses older
  Qt with a clear message. All `QT_VERSION` compatibility branches for Qt 5
  and the `splitCommandCompat()` / `disconnectSingleShot()` shims are gone
  ([#908](https://github.com/IJHack/QtPass/issues/908)). The floor is the
  oldest Qt the CI matrix builds (6.8 LTS), so a version that is only
  declared and never compiled cannot silently break
  [#1761](https://github.com/IJHack/QtPass/pull/1761)
- WebDAV mounting. It stored the WebDAV password in plain text in the
  configuration file, had no user interface at all, and the `fusedav` call on
  Linux and BSD had passed literal quote characters since 2020. Saving the
  settings once in 2.0 deletes the four `webDav*` keys, the plaintext password
  included. Sync the store with Git, or put it in a folder your system already
  syncs or mounts — see the FAQ entry
  [#1752](https://github.com/IJHack/QtPass/pull/1752)

## [1.8.6](https://github.com/IJHack/QtPass/tree/v1.8.6) (2026-12-29)

### Security <!-- markdownlint-disable-line MD024 -->

- **What the pull before a re-encryption changes is asked about.** With the
  native backend and automatic pull on, saving the recipients of a folder, or
  agreeing to re-encrypt an entry that would gain a reader, pulls first.
  Someone who can push to a shared store could use that pull to put a copy of
  an entry they cannot read in the folder, or in place of the entry you had
  agreed to, and it was re-encrypted to them. Whom you add now gets the entries
  the folder had when you saved, and an agreement holds for the entry as you
  were shown it. Anything the pull brought in or changed is left as it is and
  asked about, or reported when QtPass cannot read it. If the pull changed the
  recipient list you just saved, every entry that would gain a reader is asked
  about; so is an entry you copied or agreed to when the pull changed the list
  it follows, and an entry in a sub-folder whose own list the pull removed.
  Found while following up a report by
  [Inanna Malick](https://github.com/inanna-malick).
- The Windows installer ships the newest Qt 6.12 patch release instead of
  Qt 6.8.3. Open-source Qt 6.8 gets no more patch releases, so Qt fixes no
  longer reached it. This brings the Qt fixes for CVE-2026-131915
  (`QXmlStreamReader`) and CVE-2026-95611 (Qt SVG), which the code of QtPass
  itself does not reach. CVE-2026-124650 (a crash when Qt loads a crafted
  font from the system) is not fixed yet in any open-source Qt release; the
  installer gets that fix with the next build after Qt releases it in 6.12
  ([#2589](https://github.com/IJHack/QtPass/issues/2589)). The macOS dmg
  stays on Qt 6.11, so it still runs on macOS 13.
- "Copy Link Location" in the right-click menu of an entry, or of one of its
  fields, copies the link as a secret: marked for clipboard history and
  cleared with the autoclear. Qt's own action put it on the clipboard bare,
  and a link can carry a token (scan finding ANT-2026-F6XDGDW8).
- Ctrl+Insert (and F16) on a content search result copies it as a secret.
  Only Ctrl+C was taken over by QtPass, so the other Copy keys put the
  decrypted line on the clipboard without the hint that keeps it out of
  clipboard history, and without the autoclear. Every Copy key now copies
  the current result line as a secret; Ctrl+C there used to copy the
  password of the entry selected in the hidden tree (scan finding
  ANT-2026-8O2CHMNT).
- The autoclear also takes a secret left in the primary selection. Drag
  over a PIN, then Select All and Copy by keyboard: the whole text went to
  the clipboard and replaced the PIN in what QtPass tracks, while the PIN
  was still in the selection (middle-click paste on X11 and Wayland). It
  stayed there past the autoclear. Both are tracked now (scan finding
  ANT-2026-4LOQS7PG).
- A shown password is never a link. With "Hide password" off, or with the
  entry shown as it is, a password that looks like a web address (a reset
  link, a URL with a token) was a link in the main window, and a click
  handed it to the browser, its history and the command line of the URL
  handler. The password row and the as-is view now show plain text; a web
  address in a field or in the notes is still a link (scan finding
  ANT-2026-BSMYXPM7).
- A key's user ID is shown as one line of plain text. A line or paragraph
  separator (U+2028, U+2029) in the user ID of a key drew a second line in
  the Users dialog that read as the key's own details, and passed through
  into messages that name a key. Those characters, control characters and
  the bidirectional overrides are now shown as U+FFFD in the list, and left
  out of messages (scan finding ANT-2026-L5TYQ24U).
- A web address becomes a link only when it is plain ASCII. The link text
  is the address as stored, so a right-to-left letter, a bidirectional
  override or a look-alike letter in the host made a link read as another
  address than the one it opens. Such an address now stays plain text (scan
  findings ANT-2026-T20GJXZU and ANT-2026-OVE9IV9D).
- The pass backend refuses a recipient list that is a symbolic link to a
  file that is not there. pass and QtPass both pass over such a `.gpg-id`,
  so the check of 1.8.5 for lists pass reads differently saw nothing wrong.
  A rename in the store can then give the link its target, and pass reads
  that file's lines as recipients, or as gpg options. A save below such a
  list, and a move, copy or re-encryption of a folder that holds one, is
  now refused (scan finding ANT-2026-MYROPA32).
- The Git attributes that keep encrypted files byte-for-byte now also
  protect a store that is a Git worktree, or a folder inside a larger
  repository. They were only written when the store had a `.git` folder of
  its own, so in those layouts a pushed `.gitattributes` could still make
  Git rewrite the files QtPass commits until they no longer decrypt. A
  larger repository is used only with Git on in QtPass, found where Git
  itself would look, and its lines name only the store's folder (scan
  finding ANT-2026-JWPWADT4).
- With the `pass` backend and Git on, a save that Git did not record is
  reported ("Saved, not committed"). pass stages a new entry with a plain
  `git add`, which a pushed `.gitignore` rule such as `*.gpg` turns into
  nothing, and exits 0: the entry was not committed or pushed, and a pull
  could delete it, without a word (scan finding ANT-2026-L2LXMCPM). The
  same goes for a move or copy whose entry Git did not record where pass
  wrote it, and a delete whose removal Git did not commit ("Deleted, not
  committed"; scan finding ANT-2026-V9DS85ER).
- With the `pass` backend, Users (pass init) and moving or copying a folder
  are refused when the folder holds a file or folder whose name is not
  valid UTF-8. QtPass cannot see what lies behind such a name, a recipient
  list that gives gpg an option included, while pass re-encrypts there
  (scan finding ANT-2026-MYROPA32).
- A delete is refused while a Git pull is queued or running. QtPass checks
  that what you delete is no symbolic link and lies under none, but it
  checked when you asked: a pull still in flight could turn the folder into
  a link after that, and `pass rm -rf`, queued behind the pull, then emptied
  what the link points to. Delete now says "Update in progress" and does
  nothing until the pull has finished, in both backends (scan finding
  ANT-2026-PME28PZX).
- The question before an edit is asked for an entry whose name starts with
  `:` too. 1.8.5 made such a name a name in the store, but this one check
  still built the path the old way, did not find the entry, and let the edit
  go to a wider recipient list without asking (scan finding
  ANT-2026-70DZK0Q9).
- The Git runs QtPass waits for (the check whether Git knows a file, the
  commit of a recipient list, the pull and the backup commit before
  re-encryption, the commit of a re-encrypted entry) now carry
  `safe.bareRepository=explicit`, as the queued ones have since 1.8.5. They
  ran with QtPass's own environment, so the guard against a repository
  pushed into the store did not reach them (scan finding
  ANT-2026-HJOPH9D4).

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- Add password, Add folder and both Rename actions refuse a name or folder
  that starts with a dot. The list, like `pass ls`, never shows such a name,
  so the entry, or the folder with everything in it, was gone from QtPass
  with no way to rename it back (scan ANT-2026-6JZX4S27).
- Generate says so when pwgen fails, or exits without printing a password.
  The password field was left as it was without a word, so OK saved an
  empty password, or on Edit the old one (scan finding ANT-2026-XSIWQDME).
- With the `pass` backend, a push the remote rejected is reported as the
  failure it is, and so is one that left your commits where they were (the
  remote unreachable, a login refused). `pass git push` ends with exit 0
  whatever Git did, so QtPass took it for done, and after a save the
  entry's refresh cleared Git's error from the output before you could
  read it. A pull that stopped on a conflict, or did not merge the
  remote's changes at all, is reported as failed too, also the one before
  an edit (scan finding ANT-2026-4PDU903C).
- Return right after typing in the search box, and `qtpass NAME` handed to
  a running QtPass, open an entry that matches the text. Both acted before
  the search had run, on the tree as the previous text had left it, and
  opened its first entry. Down and then Return did the same (scan finding
  ANT-2026-ROR8PEWK).
- The Users dialog and the key list of the first-run setup show the
  keyring when one key holds something gpg cannot handle, such as a subkey
  of an unknown algorithm. gpg then exits with an error after a complete
  listing; the dialog said "Could not fetch list of available GPG keys"
  and did not open, and setup offered no key. A search for named keys that
  gpg ends with an error still gives nothing (scan finding
  ANT-2026-S38OMDEL).
- The edit dialog does not load an entry with a line longer than its fields
  hold (1 MiB of characters). 1.8.5 raised that limit and still cut a
  longer line without a word; OK then saved the cut value over the entry.
  The dialog now says the entry is too long to edit and keeps OK locked.
  Showing and copying such an entry are unchanged (scan finding
  ANT-2026-0OJ00WWX).
- Deleting a folder that Git holds nothing of works with Git on, in the
  native backend. A folder just made and still empty, or one with only files
  that were never committed, stayed in the tree: QtPass asked `git rm` to
  remove it, and Git knows no such path. Such a folder is now removed as it
  is without Git, and no commit is made
  ([#181](https://github.com/IJHack/QtPass/issues/181), ported from
  [#2506](https://github.com/IJHack/QtPass/pull/2506)).
- With the native backend, changing the recipients re-encrypts entries
  whose name starts with a dot (`.env`) and entries in hidden folders
  (`.aws/credentials`) too, as `pass init` does. They were left encrypted to
  the previous recipients, a key just removed among them, while the run
  reported success. Only `.git` and `.extensions` are left out, as pass
  leaves them out (scan finding ANT-2026-4DLI3Z4U, ported from
  [#2267](https://github.com/IJHack/QtPass/pull/2267) and
  [#2561](https://github.com/IJHack/QtPass/pull/2561)).
- With the native backend and "Automatically pull" on, the pull before an
  edit and before a re-encryption runs in the store. It ran in the folder
  QtPass was started from, so it pulled another repository or none. A
  re-encryption also stops when the pull before it stopped in a merge, or
  part way with the store behind its remote: the backup commit took the
  pulled files as your own change (scan finding ANT-2026-K22L035R, ported
  from [#2261](https://github.com/IJHack/QtPass/pull/2261)).
- Pressing OK in the edit dialog without changing the notes keeps them as
  the entry held them. The editor turns a carriage return, a Windows line
  end, U+2028, U+2029 or U+FDD0 into a plain line break, so such notes were
  rewritten on every save, even when only the password changed (scan
  finding ANT-2026-S22NOKXC, ported from
  [#2551](https://github.com/IJHack/QtPass/pull/2551)).

### macOS

- `scripts/release-mac.sh` can sign and notarize the `.dmg`. Set
  `MAC_SIGN_IDENTITY` to a "Developer ID Application" identity and
  `MAC_NOTARY_PROFILE` to a saved `notarytool` profile; without them the
  build is unsigned as before. The script now builds the `.dmg` with
  `create-dmg`, as the release workflow does, and no longer needs `pandoc`
  or `appdmg` (ported from
  [#1943](https://github.com/IJHack/QtPass/pull/1943)).
- The app bundle says it is an application (`CFBundlePackageType`) and
  carries its full version, which Gatekeeper wants from a notarized app
  (ported from [#1953](https://github.com/IJHack/QtPass/pull/1953)).

## [1.8.5](https://github.com/IJHack/QtPass/tree/v1.8.5) (2026-11-30)

### Upgrade Notes <!-- markdownlint-disable-line MD024 -->

- **"Add folder" no longer copies the recipients.** A new folder has no
  `.gpg-id` of its own and uses its parent's recipients, as with `pass` (and
  as QtPass already did with a signing key), until the users dialog gives it
  a list. A copy made by an earlier version stays, and keeps its recipients
  when someone is removed above it. `find <store> -mindepth 2 -name .gpg-id`
  lists every recipient list below the top folder, such copies included. In
  a store without a signing key, remove a copy you do not need, then use
  "Re-encrypt all passwords" on that folder, since its entries stay
  encrypted to whoever they were encrypted to until then. With a signing
  key, open the users dialog for that folder instead, untick anyone who
  should no longer read it, and save (scan finding ANT-2026-3I1PV36T,
  [#2248](https://github.com/IJHack/QtPass/pull/2248) on main).
- **WSL with a signing key: pass inside WSL now checks the signature.**
  QtPass never handed the signing key to `pass` running in WSL, so `pass`
  there did not check `.gpg-id.sig`. It does now: with a signing key set,
  the store needs a signed `.gpg-id`, and WSL's own GnuPG needs that key
  imported, or `pass` refuses to save and re-encrypt. The password length
  and character set did not reach WSL either; they do now.
- **Some OTP entries give no code instead of a wrong one.** An
  `otpauth://` URI naming a hash function QtPass does not have
  (`algorithm=SHA384`, `MD5`) is refused, where 1.8.4 and earlier gave the
  SHA-1 code; that code was only right where the service really uses SHA-1
  under the wrong label. A bare secret with characters a secret is not
  written with (anything but letters, digits 0 to 8, spaces, `-`, `.`, `_`
  and `=`) is refused too, also in an entry saved before. Such an entry
  shows "Invalid OTP secret" in the edit dialog: correct the `algorithm`,
  or write the secret without the extra characters.

### Security <!-- markdownlint-disable-line MD024 -->

- A gpg, Git or pass run that will not end can now be stopped. QtPass runs
  them one at a time and waited for each without limit, so a store entry
  crafted to keep gpg busy for minutes held up every later show, save and
  Git step, while the window looked usable again after its 30-second
  watchdog. When that watchdog fires while a run still goes, a Stop button
  in the status bar names it and ends it, and what is queued behind it goes
  on. For a run that changes the store, such as `pass init` or a Git step,
  it asks first, as stopping one can leave it half done. Nothing stops a run
  by itself, as a decrypt may be waiting for a passphrase. On Windows, and
  with Qt older than 6.7, only the command QtPass started is ended, not what
  it started in turn, such as the gpg run by `pass` (scan finding
  ANT-2026-5ZCF42YU).
- A recipient list signed with a revoked signing key, or with a signing key
  held by more than one key, is no longer accepted as signed. QtPass took
  any good signature by the configured key, also one gpg reported as made by
  a revoked key; and gpg reports a revocation only for the key it picks, so
  someone holding a revoked signing key's secret could bind it as a subkey
  of their own key and have gpg call a list they signed good. The message
  names both keys. Lost convenience: binding a key as a subkey needs only
  its public part, so anyone whose key update you import can make every
  signed list be refused this way; delete the key that claims your signing
  key to undo it (scan finding ANT-2026-51HP7K09).
- Importing a key that gpg cannot read cleanly no longer leaves the keyring
  broken. gpg merges a certification it cannot parse into the key, reports a
  failure and exits with an error, and from then on every gpg run that reads
  that key fails too, so no entry encrypted to it could be shown or saved
  until the key was cleaned with gpg by hand. The Import key dialog now has
  gpg read the block first without importing anything, and refuses one gpg
  cannot read cleanly (scan finding ANT-2026-T7LG2V4L).
- A mail address in a recipient list now encrypts only to a key with exactly
  that address. gpg reads a bare address as part of a user ID, so
  `bob@example.com` also matched a key for `notbob@example.com`, and once
  Bob's key had expired or was missing, the entry was encrypted to that
  other key without a word; a signed list did not help, as it signs the
  address. The native backend now hands an address to gpg in angle brackets,
  gpg's exact form. Lost convenience: a line that relied on matching part of
  an address matches nothing; write the whole address or the key's
  fingerprint. The pass backend passes the lines to gpg itself and is
  unchanged, and its checks before a pass run probe the lines as pass will
  (scan finding ANT-2026-989BJN2S).
- A signing key exported for pass in `PASSWORD_STORE_SIGNING_KEY` now counts
  when no signing key is set in QtPass. QtPass removed the variable from the
  environment of every pass it ran whenever its own field was empty, which
  turned pass's check of the recipient list's signature off, and checked
  nothing itself, so someone who could push to a shared store could add
  their key to a list unnoticed. The exported key is now used by pass and by
  QtPass's own checks. Lost convenience: while the variable is exported,
  signature checks cannot be turned off in QtPass (scan finding
  ANT-2026-3RLKFIL7).
- A store folder typed in Settings now opens as the profile it belongs to,
  with that profile's signing key. It kept the profile that was active
  before, so a signed profile's store typed under a profile without a
  signing key was opened with every recipient-list signature check off, and
  someone who could push to it could add their key to its list unnoticed. Of
  several profiles on one folder, the active one is kept, else one with a
  signing key is taken; a folder inside a signed profile's store takes that
  profile's signing key. Whether two existing folders are the same is left
  to the file system, so a store typed in another case still counts where
  case is ignored; other paths compare without case on Windows and macOS.
  Not covered: a folder above a signed profile's store (scan finding
  ANT-2026-499FI4VU).
- Re-encrypting a folder now asks before it hands an entry copied in from
  elsewhere to the folder's recipients, with the native backend.
  Re-encryption decrypted every entry in the folder and encrypted it to the
  folder's list, whoever could read it before: someone on one folder's list
  who can push to a shared store could copy an entry from a folder they
  cannot read into theirs, and the next save of that folder's recipients
  gave them its plaintext. An entry that would become readable by someone on
  the list who cannot read it now, and whom you did not just add, is now
  left as it is and named, and QtPass asks whether to re-encrypt it; nothing
  is pushed automatically while such entries are left. Taking readers away,
  adding someone, and what you copy in yourself work as before. Who reads an
  entry is judged by the recipient IDs it carries, so an entry crafted to
  name a reader it does not have still passes; a yes is not bound to the
  entry's bytes, and whom you removed is not tracked per entry across runs
  (scan finding ANT-2026-SEN4VBBB,
  [#2375](https://github.com/IJHack/QtPass/pull/2375) on main).
- With the pass backend too, saving a folder's recipients, and moving,
  renaming or copying an entry or folder, now ask before an entry there
  would become readable by someone on its recipient list who cannot read it
  now, and whom the change does not add: a copy someone pushed in from a
  folder you are not on, say. pass re-encrypts every entry itself, so QtPass
  checks before it runs and names those entries; No runs nothing, Yes lets
  pass go on as before. Who reads an entry is judged by the recipient IDs it
  carries, as with the native backend, so an entry crafted to name a reader
  it does not have still passes (scan finding ANT-2026-SEN4VBBB,
  [#2391](https://github.com/IJHack/QtPass/pull/2391) on main).
- Saving an edit of an existing entry now asks when the folder's recipient
  list would let someone read it who cannot read it now, and names them with
  their key IDs; the tree shows a folder whose name ends in `.gpg` with that
  ending. Someone on the store's top list who can push to a shared store
  could remove a sub-folder's recipient list, or rename the folder to
  `admins.gpg` (which the tree showed as `admins`), and your next edit of an
  entry there was encrypted to the top list, them included, without a word.
  Lost convenience: saving over an entry whose readers the list would widen
  asks once. A new entry is not asked about. Who reads an entry now is
  judged by the recipient IDs it carries, which whoever can push can write:
  one push that changes the list (or renames the folder) and also
  re-encrypts the entries there to name the new key gets no question on 1.8;
  main keeps the paths it saved for that case (scan finding
  ANT-2026-VO6BE4T0, [#2382](https://github.com/IJHack/QtPass/pull/2382) on
  main).
- The Users dialog ticks only the keys a folder's list names exactly. It
  ticked every key gpg's key search found for the list's lines, and that
  search also finds keys that only resemble a recipient: someone whose key
  you imported could add a recipient's address as a user ID of their own
  key, or bind a recipient's key to theirs, and after you imported the
  update, pressing OK without looking added their key to the folder. Now a
  fingerprint or key ID ticks the key whose primary key it names, and an
  address or name the key whose user ID or address it equals; a line that
  matches no key, or more than one, is kept as written, so OK neither adds
  nor drops anyone (scan finding ANT-2026-8Z9SUHAD,
  [#2380](https://github.com/IJHack/QtPass/pull/2380) on main).
- A name that starts with `:` is a name in the store. Qt takes such a name
  for a resource path, which counts as absolute, so QtPass did not join it
  onto the store folder: an entry or folder named `:team` was hidden from
  the tree and the search, a drag into a folder or a move used the bare
  name, and the pass backend looked at the wrong place before saving (scan
  finding ANT-2026-70DZK0Q9,
  [#2377](https://github.com/IJHack/QtPass/pull/2377) and
  [#2378](https://github.com/IJHack/QtPass/pull/2378) on main).
- A recipient key that another key also holds is refused instead of
  encrypted to, with the native backend. gpg looks a `.gpg-id` fingerprint
  up among subkeys too, and anyone can bind another person's public key to
  their own as a subkey: after you imported such an update of a colleague's
  key, every entry saved or re-encrypted for the person the line names went
  to that colleague instead, without a word, and no access to the store was
  needed. Saving, re-encrypting and changing recipients now refuse a key ID
  or fingerprint line (grouped with spaces too) that more than one key
  holds, and name both keys; so does a gpg that cannot list its keyring.
  Lost convenience: such a folder cannot be saved to until the key that
  claims the other's is deleted (scan finding ANT-2026-ZQIJE21W,
  [#2383](https://github.com/IJHack/QtPass/pull/2383) on main).
- A save whose gpg could not even be started is reported as failed again,
  with Git on. The commit queued behind it ran before the start failure was
  delivered, so the save was judged by the commit alone: with a pushed
  `.gitattributes` making that commit find a change, QtPass closed the edit
  dialog as saved while the entry kept its old password. A command that
  cannot start is now reported before the next one starts, as every other
  failure already was (scan finding ANT-2026-6ZWVCC4I).
- Copying a folder with the `pass` backend is refused when the folder holds
  a symbolic link. pass copies with `cp -r`, which on macOS and the BSDs
  follows a link inside the folder: someone who can push to a shared store
  could put a link to a file in your home folder there, and copying the
  folder copied that file into the store. Refused on every system; remove
  the link first. Moving the folder is unaffected.
- Moving or copying with the `pass` backend no longer goes through a link
  to a file outside the store. Someone who can push to a shared store could
  add an entry that is such a link, or put one where the copy lands; pass
  followed it, carrying an entry out of the store or writing over the file
  it points to. QtPass now refuses such a move or copy (scan finding
  ANT-2026-3KTRAFFH). The check looks where pass puts the item: pass moves
  an entry into a folder, or a link to one, of the destination's name, and
  takes an entry beside a folder of the same name. A move or copy onto
  something already where pass would write is refused too: dropping an
  entry on a folder that holds one of that name, renaming onto a taken
  name, or copying a folder into one that holds a folder of its name. That
  last one used to merge the two folders; rename one first.
- An entry saved or edited with the native backend and Git is committed
  even when the store's `.gitignore` matches it. Someone who can push to a
  shared store could push a rule such as `*.gpg`; the entry then stayed an
  ignored, uncommitted file, which a later pull could delete. QtPass now
  stages the files it writes with `git add -f` (scan finding
  ANT-2026-L2LXMCPM).
- "Export my public key" no longer saves through a symbolic link. Someone who
  can push to a shared store could push a link under the name the dialog
  proposes (the key's fingerprint) into a store folder; saving there wrote
  the key to the file the link points to, outside the store. QtPass now
  refuses a link at the chosen name (scan finding ANT-2026-T5AWA17S).
- Git no longer reads the config of a repository pushed into the store.
  Someone who can push to a shared store could push a folder laid out as a
  bare repository, with a config that names a command (`core.fsmonitor`);
  saving an entry in that folder ran it. QtPass now sets
  `safe.bareRepository=explicit` for every Git it runs, and for the Git that
  `pass` runs (Git 2.38 or newer; scan finding ANT-2026-HJOPH9D4).
- The pass backend refuses a recipient list that `pass` reads differently
  from QtPass. `pass` 1.7.4 hands the lines of `.gpg-id` to `gpg` without a
  `--` when it re-encrypts, so a line that starts with a dash is a `gpg`
  option. Someone who can push to a shared store could push such a line and
  have the next move, copy or Users save run a program. QtPass now refuses to
  run `pass` when a list it would use has a line that starts with a dash, a
  byte-order mark, a NUL byte, a carriage return, invalid UTF-8, other
  whitespace than blanks and tabs, or a last line without a line end. Saving
  the folder in Users writes the list anew (scan finding ANT-2026-MYROPA32).
- With a signing key, the native backend no longer takes a signed Git commit
  or tag as a signed `.gpg-id`. Git signs those the same way, and with
  signed commits the signing key signs them. Someone who can push to a
  shared store could push such a commit and its signature as `.gpg-id` and
  `.gpg-id.sig`; its lines then became the recipients (scan finding
  ANT-2026-NOWX23I7).
- The pass backend ends the options with `--` before an entry's path. An
  entry name that begins with `-` was read as an option to `pass show`,
  `otp`, `insert`, `rm`, `mv` and `cp`. Someone who can push to a shared
  store could push an entry named `--` beside a `.gpg` link at the store
  root; showing it decrypted the file the link points to outside the store
  (scan finding ANT-2026-BQMURTO3).
- A pushed `.gitattributes` can no longer make Git rewrite encrypted
  entries. Someone who can push to a shared store could add a line such as
  `*.gpg text`; Git then changed the ciphertext on commit or checkout, and
  the entry no longer decrypted while the save looked fine. QtPass now pins
  `*.gpg`, `.gpg-id` and `.gpg-id.sig` as byte-for-byte in the store's own
  `.git/info/attributes`, which outranks the pushed file (scan finding
  ANT-2026-JWPWADT4).
- Re-encryption no longer lets a file in a shared store write a file of its
  own choosing. QtPass asked gpg which keys an entry was encrypted to
  without telling it what to do with the data, so gpg guessed: a `.gpg`
  file that holds OpenPGP data but is not encrypted was written out under
  its name without `.gpg`, also through a link under that name, over a file
  outside the store. gpg is now told to decrypt and only list the keys, and
  nothing it would write is kept (scan finding ANT-2026-YG619YO8).
- Deleting a folder that is really a link no longer empties the folder it
  points to. Someone who can push to a shared store could add such a link;
  the `pass` backend now refuses to delete it and the native backend removes
  only the link. A folder or entry the tree shows under such a link is not
  deleted either (scan finding ANT-2026-PME28PZX).
- Decrypting an entry cannot fill QtPass's memory any more: gpg stops at
  64 MiB of plaintext (`--max-output`, also for the `pass` backend through
  `PASSWORD_STORE_GPG_OPTS`). An OpenPGP message is compressed, so a small
  entry in a shared store could expand to gigabytes when shown, searched or
  re-encrypted (ported from
  [#2051](https://github.com/IJHack/QtPass/pull/2051))
- `.templates` and `.default_template` are read only as the regular files
  they claim to be, and only up to 64 KiB: a link to a device that never
  ends (`/dev/zero`) made QtPass read forever on the GUI thread (ported from
  [#2051](https://github.com/IJHack/QtPass/pull/2051))
- An `otpauth://` line is never split into a field, also not when the
  template lists `otpauth`: without its scheme the value no longer counted
  as a shared secret and was shown, seed and all (ported from
  [#2051](https://github.com/IJHack/QtPass/pull/2051))
- With the `pass` backend in WSL, the signing key reaches `pass`, so it
  checks `.gpg-id.sig` there as well; see the upgrade notes (ported from
  [#2051](https://github.com/IJHack/QtPass/pull/2051))
- Text selected and copied from a shown entry (Ctrl+C, the context menu, a
  drag, or the X11/Wayland selection) carries the same "secret" hints as a
  copy button's, so clipboard history leaves it out, and is cleared with the
  rest when autoclear runs. That includes a hidden password shown with the
  eye button, whose selection never goes out as plain text, not even for a
  moment (ported from [#2051](https://github.com/IJHack/QtPass/pull/2051)
  and [#2053](https://github.com/IJHack/QtPass/pull/2053))
- Emptying the search box leaves no entry current in the tree. The search
  made its first hit current and clearing it kept that, out of sight, so
  Users, Add password and Add folder acted on the hit's folder instead of
  the store: removing a colleague changed a subfolder's recipients and left
  them on the store's own list (ported from
  [#2236](https://github.com/IJHack/QtPass/pull/2236))
- Import key reads only gpg's own status lines for the fingerprint it asks
  you to verify. gpg repeats the key's user ID on an earlier line, and a
  user ID containing `[GNUPG:] IMPORT_OK 1 <hex>` named that fingerprint
  instead of the key's own (ported from
  [#2238](https://github.com/IJHack/QtPass/pull/2238))
- The search lists only entries of the current store. After a profile
  switch it still matched the previous store's entries, which the tree
  keeps loaded, and showed them when nothing in the current store matched;
  Return opened one, and saving it re-encrypted it to the current store's
  recipients (ported from
  [#2239](https://github.com/IJHack/QtPass/pull/2239))
- A folder in the store that leads back into its own path, such as a
  planted link `x -> .`, a link to a folder above the store, or two links
  pointing at each other, is listed by its name but never opened. Such a
  folder expanded without end, and the search, which expands the whole
  tree, loaded it level after level until QtPass ran out of memory. Links to
  folders elsewhere are opened as before (scan finding ANT-2026-A8D6Z9HP,
  [#2242](https://github.com/IJHack/QtPass/pull/2242) on main)

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- Switching to a profile with its own Git settings no longer changes the Git
  page. The profile's "Use Git", "Automatically push" and "Automatically
  pull" replaced the Git page's values for good, so every profile without
  Git settings of its own then ran with them: a store you push by hand had
  each save pushed, or saves stopped being committed. The profile's values
  now apply only while it is active (scan finding ANT-2026-VB865RAT).
- Checking a `.gpg-id.sig` can no longer freeze QtPass. gpg checked every
  signature in the file, each against the key it names, and someone who can
  write to the store could fill it with signatures by a key built to be
  slow; a pipe under either name blocked it for good. QtPass now reads the
  list and its signature itself, only as regular files and the signature
  only up to 4 KiB, and gpg checks copies of those bytes and stops at the
  first bad signature (scan finding ANT-2026-XQUAU1HG,
  [#2336](https://github.com/IJHack/QtPass/pull/2336) on main).
- **Rename folder** and **Rename password** no longer move an entry out of
  the store when the new name goes through a linked folder and back with
  `..` (for example `handbook/../team-old`, with `handbook` a link another
  writer put in the store). The check judged the name as text, but the
  rename followed the link first. Without `pass`, move and copy now clean
  the name first, so the entry lands where the check said (scan finding
  ANT-2026-MVI4DGGO, [#2333](https://github.com/IJHack/QtPass/pull/2333) on
  main).
- Content search skips links. A link to a file in the store was searched
  like an entry, so a matching line from the file it points to, outside the
  store, showed among the results (scan finding ANT-2026-5W0UHRED,
  [#2331](https://github.com/IJHack/QtPass/pull/2331) on main, which also
  reads each entry without following a link that a pull put there during
  the search).
- Key generation refuses a pasted name, email or passphrase with a line
  break, also a Unicode line or paragraph separator that the name field
  shows as a space. Pasted text could otherwise add gpg directives such as
  `%pubring` with a file of its choosing, which gpg then overwrote (scan
  finding ANT-2026-7HDPIZ0N,
  [#2326](https://github.com/IJHack/QtPass/pull/2326) on main).
- Key generation no longer stores the new key without a passphrase when the
  pasted name holds half of an emoji. The passphrase was then added after
  gpg had already created the key. Such a name or passphrase is now refused
  (scan finding ANT-2026-NBW31RDB,
  [#2324](https://github.com/IJHack/QtPass/pull/2324) on main).
- The edit dialog no longer cuts a password or field longer than 32767
  characters, such as a key file kept as one line of base64. Such a line was
  loaded and pasted shortened, without a word, and saved shortened over the
  entry, even when only the notes changed. A line now holds up to 1 MiB of
  characters; a longer one is still cut (scan finding ANT-2026-0OJ00WWX,
  [#2316](https://github.com/IJHack/QtPass/pull/2316) on main, where the
  edit dialog refuses such an entry instead).
- The users dialog lists a key under its first user ID with the best
  validity, not always under its primary one. A key you certified could
  otherwise be shown as valid under a name its owner added later and nobody
  certified (scan finding ANT-2026-I8UP2BUX,
  [#2310](https://github.com/IJHack/QtPass/pull/2310) on main).
- After a failed save in the edit dialog, Enter tries the save again. The
  keyboard focus was left on Cancel, so the next Enter closed the dialog
  without a question and dropped the typed password (scan finding
  ANT-2026-FJJBL9H5, [#2306](https://github.com/IJHack/QtPass/pull/2306) on
  main).
- The text of an entry below its fields is shown, and so selected and
  copied, with its whitespace as stored: two spaces in a row became one and
  indentation was dropped
  ([#210](https://github.com/IJHack/QtPass/issues/210), broken again since
  1.4.0), and a tab became a space; also in a field value with a link in it.
  Only a run of more than 1000 spaces is shown shorter (ported from
  [#2178](https://github.com/IJHack/QtPass/pull/2178))
- Generating a key refuses a passphrase that starts or ends with a space or
  a tab, and says so: `gpg` cut those off, so the new key was protected
  without them and then refused the passphrase as typed twice (ported from
  [#2179](https://github.com/IJHack/QtPass/pull/2179))
- Return in the search box only searches. In content search it also opened
  the entry current in the tree, one the user had not asked for, also on an
  empty search box; in the name search it decrypted the first hit twice.
  Return on a content search result opens that result (ported from
  [#2180](https://github.com/IJHack/QtPass/pull/2180))
- A profile name cannot contain `/` or `\`: a name such as "Work/Client"
  was saved a level too deep in the settings and came back as a profile
  "Work" without folder or signing key (ported from
  [#2181](https://github.com/IJHack/QtPass/pull/2181))
- "Hide on close" and "Start minimized" hide the window only into a tray
  icon. Without one, closing the window left QtPass running invisibly, with
  the last entry in it and the password on the clipboard (ported from
  [#2185](https://github.com/IJHack/QtPass/pull/2185))
- With "Automatically push", a push that fails after a save stays on screen
  in red, as one from the Push button does. The refresh of the entry
  emptied the output before git's error was shown, so the save looked
  pushed while it was only committed locally (ported from
  [#2182](https://github.com/IJHack/QtPass/pull/2182))
- With the `pass` backend, the pull before an edit ("Automatically pull")
  pulls the configured store; it pulled `~/.password-store`, and the edit
  dialog opened on the old copy of the entry. A failed pull is now said in
  the status bar (ported from
  [#2183](https://github.com/IJHack/QtPass/pull/2183))
- Without Git (the default), a delete, rename or move that fails on disk
  says so. A folder delete left what it could not remove without a word,
  renaming an entry to a name its folder already had did nothing, and a
  forced move that failed had already deleted the destination entry
  (ported from [#2184](https://github.com/IJHack/QtPass/pull/2184))
- Giving up on a content search stops it with the native backend: it used
  to go on decrypting the rest of the store, unseen, after the search box
  was emptied, the content search button released or the panel autoclear
  ran (ported from [#2186](https://github.com/IJHack/QtPass/pull/2186))
- Saving in the edit dialog keeps no-break spaces in notes the user did not
  touch: every one became a plain space, which changed passphrases and
  recovery codes written with them (ported from
  [#2134](https://github.com/IJHack/QtPass/pull/2134) in
  [#2137](https://github.com/IJHack/QtPass/pull/2137))
- Saving in the edit dialog writes field lines the user did not touch back
  as they were: a field with an empty value (`recovery:`) was dropped, a
  value lost its own surrounding spaces, and `key:value` became
  `key: value` ([#2148](https://github.com/IJHack/QtPass/pull/2148))
- The password keeps a leading or trailing space when shown, copied, put in
  a QR code or revealed with the eye button: the panel trimmed it, a
  different password than the stored one (ported from
  [#2149](https://github.com/IJHack/QtPass/pull/2149) in
  [#2150](https://github.com/IJHack/QtPass/pull/2150))
- A line break pasted into the password or a field of the edit dialog no
  longer ends its line: a password pasted as a selection that began on the
  line above was saved as an empty first line, so Ctrl+C copied nothing and
  the password showed among the notes
  ([#2165](https://github.com/IJHack/QtPass/pull/2165))
- With the native backend and Git, the commit for a changed recipient list
  names `.gpg-id` relative to the store ("Added work/.gpg-id using
  QtPass."), as the other commits name their entry. It gave the local path,
  so the account name and folder layout went into the shared history with
  the push; a copied entry's commit too (ported from
  [#2196](https://github.com/IJHack/QtPass/pull/2196))
- Re-encrypting with the native backend fails, naming the folder, when a
  folder in the store cannot be read. It looked empty, so its entries kept
  their old recipients, a key just removed among them, while QtPass
  reported "Re-encryption completed"; and a run with failures no longer
  pushes, also with automatic pushing on (ported from
  [#2201](https://github.com/IJHack/QtPass/pull/2201))
- With Git run through WSL (`wsl git`), deleting or renaming a folder whose
  name ends in whitespace acts on that folder. The path from `wslpath` was
  trimmed, so "team" followed by a space became its neighbour `team`, and a
  folder named with a single blank became the whole store (ported from
  [#2204](https://github.com/IJHack/QtPass/pull/2204))
- A content search still running when Settings change the store or the
  backend no longer lists its matches for the store now open: accepting
  Settings cancels it, and matches the other backend reports are dropped
  (ported from [#2205](https://github.com/IJHack/QtPass/pull/2205))
- An `otpauth://` URI whose parameter names are written with capitals
  (`Digits=8`, `Period=60`, `Algorithm=SHA256`) gives the code those
  parameters ask for; they were ignored, so the code used 6 digits, 30
  seconds and SHA-1 (ported from
  [#2192](https://github.com/IJHack/QtPass/pull/2192))
- An OK in the edit dialog writes an untouched `OTP:` line back as it was
  read. It was rewritten into QtPass's own form on every save, which wrote
  the defaults over capitalised parameters and lost the text after a `#`
  (recovery codes, a remark). A value typed into the field is still written
  as a URI, and keeps what follows its `#` (ported from
  [#2193](https://github.com/IJHack/QtPass/pull/2193))
- An `otpauth://` URI naming a hash function QtPass does not have
  (`algorithm=SHA384`, `MD5`) gives no OTP code and marks the field as
  invalid, as an HOTP URI does; it gave the SHA-1 code without a warning,
  and saving the entry wrote it back without its `algorithm`. Other
  spellings of the supported ones (`SHA-256`, `HmacSHA256`) now give the
  right code (ported from
  [#2194](https://github.com/IJHack/QtPass/pull/2194))
- A URI of another scheme typed or pasted into the OTP field (a Google
  Authenticator export, `otpauth-migration://offline?data=…`, `steam://`,
  `zbarimg` output with its `QR-Code:` prefix) is marked as invalid and
  kept as typed. It was taken for a base32 secret made of its leftover
  letters, with a running code that was not the account's, and the export
  was saved as that secret. A bare secret may hold letters, digits, spaces,
  `-`, `.`, `_` and `=` padding (ported from
  [#2198](https://github.com/IJHack/QtPass/pull/2198) and
  [#2207](https://github.com/IJHack/QtPass/pull/2207))
- Ctrl+C with text selected in the shown entry (a login, a URL, a note)
  copies that text. It copied the entry's password instead and cleared the
  selection; only the context menu's Copy took the selection. With nothing
  selected, Ctrl+C copies the password as before (ported from
  [#2202](https://github.com/IJHack/QtPass/pull/2202))
- For an entry saved with CRLF line ends, Ctrl+C and "Always copy" copy
  the password without the carriage return, as the password row's copy
  button already did (ported from
  [#2189](https://github.com/IJHack/QtPass/pull/2189)). Saving such an
  entry in the edit dialog still writes it with LF line ends in 1.8; 2.0
  keeps them
- A TOTP seed stays off the screen and the clipboard wherever it sits. An
  `OTP:`/`TOTP:` field holding a seed, written as the entry's first line,
  was shown and copied as the password and gave no code; a password that
  only starts like one (`totp:Secr3t!`) is still the password. An
  `otpauth://` URI after a list dash, in quotes, behind other text or a
  second colon, or split as `otpauth: //`, showed `secret=` in the main
  window, also with "Hide password" on (ported from
  [#2190](https://github.com/IJHack/QtPass/pull/2190),
  [#2191](https://github.com/IJHack/QtPass/pull/2191),
  [#2199](https://github.com/IJHack/QtPass/pull/2199) and
  [#2209](https://github.com/IJHack/QtPass/pull/2209))
- The split `otpauth: //…` line that the edit dialog saved with `otpauth` in
  the template gives its OTP code, read as the URI without the blanks. It
  never gave a code, and since the change above it was hidden as well. The
  entry is kept as written (ported from
  [#2226](https://github.com/IJHack/QtPass/pull/2226))

## [1.8.4](https://github.com/IJHack/QtPass/tree/v1.8.4) (2026-10-26)

### Security <!-- markdownlint-disable-line MD024 -->

- A copied password carries the KDE password hint on FreeBSD and OpenBSD
  too, as it did on Linux, so Klipper, CopyQ and cliphist keep it out of
  their history (ported from [#2038](https://github.com/IJHack/QtPass/pull/2038),
  [#2039](https://github.com/IJHack/QtPass/pull/2039))

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- Started from a terminal, QtPass no longer freezes when Git wants HTTPS
  credentials or SSH a passphrase or host key. They prompted on that
  terminal, unseen, and every decrypt and save waited behind them; child
  processes now start without a controlling terminal, so Git and SSH use
  `SSH_ASKPASS`/`GIT_ASKPASS` when set and otherwise fail with an error
  QtPass shows. Needs Qt 6.7 or newer; older builds behave as before (ported
  from [#2016](https://github.com/IJHack/QtPass/pull/2016),
  [#2040](https://github.com/IJHack/QtPass/pull/2040))
- GNOME shows the QtPass icon for its window: `StartupWMClass` in the
  desktop entry ties the window to it (ported from
  [#1975](https://github.com/IJHack/QtPass/pull/1975), by
  [@carlos22](https://github.com/carlos22))

## [1.8.3](https://github.com/IJHack/QtPass/tree/v1.8.3) (2026-10-06)

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- Saving an entry no longer loses what was typed when it fails. The password
  dialog closed as soon as OK was pressed and gpg ran afterwards, so a missing
  or expired recipient key or an unusable `.gpg-id` lost the entry. The dialog
  now stays open until the entry is written, locked and showing "Saving…"; on
  failure the fields come back with the reason. Cancel, Esc and closing the window
  still work while it waits, after asking, so a save that never reports (an
  unanswered PIN prompt) cannot trap you
  ([#1944](https://github.com/IJHack/QtPass/issues/1944), ported from
  [#1951](https://github.com/IJHack/QtPass/pull/1951))

## [1.8.2](https://github.com/IJHack/QtPass/tree/v1.8.2) (2026-09-24)

### Changed <!-- markdownlint-disable-line MD024 -->

- The AppStream metainfo installs as `org.qtpass.QtPass.metainfo.xml`, the
  filename the spec derives from the component ID, instead of
  `qtpass.appdata.xml` (ported from [#1804](https://github.com/IJHack/QtPass/pull/1804)). Packagers who install the
  file themselves need the new name; the Flatpak manifest drops
  `rename-appdata-file` with this tag

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- "Automatically push" and "Automatically pull" in the settings did nothing
  since 1.8.0: [#1140](https://github.com/IJHack/QtPass/pull/1140) started
  storing them per profile and stopped writing the global keys that the
  backends and the pull-on-start actually read. Both are saved again, and
  switching profiles now applies that profile's Git flags along with its path
  and signing key (ported from [#1792](https://github.com/IJHack/QtPass/pull/1792))
- The Edit dialog turned every `key: value` line into a label-locked field
  since 1.8.0, also with templates off, so those keys could no longer be
  edited as text ([#1138](https://github.com/IJHack/QtPass/pull/1138) forced "all fields" on for [#132](https://github.com/IJHack/QtPass/issues/132)). Which lines become
  fields follows the settings again: the template's fields when templates are
  on, every `key: value` line only with "Template all fields", closes
  [#1766](https://github.com/IJHack/QtPass/issues/1766) (ported from [#1767](https://github.com/IJHack/QtPass/pull/1767))

## [1.8.1](https://github.com/IJHack/QtPass/tree/v1.8.1) (2026-09-15)

The security and data-loss fixes from the 2.0 branch, backported to the 1.8
line ([#1709](https://github.com/IJHack/QtPass/issues/1709)). Qt 5.15 and Qt 6 are both still supported.

### Security <!-- markdownlint-disable-line MD024 -->

- Windows/WSL: commands run through `wsl --exec` instead of the distribution's
  login shell, so entry paths, `.gpg-id` recipients and commit messages are no
  longer word-split or `$()`-expanded (a hostile shared store could run code
  inside WSL). Binaries reachable only through PATH additions in shell rc
  files are no longer found [#1723](https://github.com/IJHack/QtPass/pull/1723) (ported from [#1686](https://github.com/IJHack/QtPass/pull/1686))
- The key-generation dialog no longer shows the passphrase in clear text in
  the batch template box; it is spliced in only when the key is generated, and
  batch keywords are matched the way gpg does, so an expert-mode template
  cannot produce an unprotected key by accident [#1718](https://github.com/IJHack/QtPass/pull/1718) (ported from [#1687](https://github.com/IJHack/QtPass/pull/1687), [#1694](https://github.com/IJHack/QtPass/pull/1694))
- The re-encryption backup commit stages tracked files only, so a stray
  plaintext export or editor swap file in the store is no longer committed and
  auto-pushed; Init stages a new folder's untracked `.gpg-id` itself
  [#1713](https://github.com/IJHack/QtPass/pull/1713) (ported from [#1685](https://github.com/IJHack/QtPass/pull/1685), [#1698](https://github.com/IJHack/QtPass/pull/1698))
- Every gpg encrypt call passes `--no-encrypt-to` and `--compress-algo=none`,
  as `pass` does, so an `encrypt-to` line in the user's `gpg.conf` can no
  longer add a recipient the `.gpg-id` never listed [#1725](https://github.com/IJHack/QtPass/pull/1725) (ported from [#1720](https://github.com/IJHack/QtPass/pull/1720))
- Only launchable `http(s)` URLs become clickable links in the password pane
  and the text browser; `ssh://`, `ftp://`, `sftp://`, `webdav://` and URLs
  with embedded credentials are shown as text [#1726](https://github.com/IJHack/QtPass/pull/1726) (ported from [#1719](https://github.com/IJHack/QtPass/pull/1719))
- Single-instance IPC: a stale socket left behind by a crash no longer
  disables it permanently (launcher clicks did nothing), the socket is
  restricted to the owning user, and a launch whose forward fails opens a
  window instead of exiting silently [#1728](https://github.com/IJHack/QtPass/pull/1728) (ported from [#1721](https://github.com/IJHack/QtPass/pull/1721))
- An out-of-range `passwordCharsSelection` in the settings file is clamped to
  "All characters" when loaded instead of indexing the character-set table
  out of bounds when the Settings dialog opens [#1724](https://github.com/IJHack/QtPass/pull/1724) (ported from [#1715](https://github.com/IJHack/QtPass/pull/1715))

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- "New folder" wrote a zero-byte `.gpg-id`, shadowing the parent recipients
  and breaking every insert in that folder; it is now seeded from the parent
  recipients, and never left unsigned when a signing key is configured (the
  folder then inherits the parent's signed list) [#1714](https://github.com/IJHack/QtPass/pull/1714) (ported from [#1688](https://github.com/IJHack/QtPass/pull/1688), [#1695](https://github.com/IJHack/QtPass/pull/1695))
- `.gpg-id` recipients gpg would accept (v6 fingerprints, user IDs, `=exact`
  selectors) were dropped silently and then erased on the next UsersDialog
  save; refused lines are now logged instead [#1710](https://github.com/IJHack/QtPass/pull/1710) (ported from [#1684](https://github.com/IJHack/QtPass/pull/1684))
- The password pane showed `&amp;`, `&quot;`, `&gt;` for values containing
  `&`, `"`, `>`, and the open-in-browser tooltip did the same for URLs with
  query strings; the tooltip also stays on one line [#1712](https://github.com/IJHack/QtPass/pull/1712) (ported from [#1683](https://github.com/IJHack/QtPass/pull/1683), [#1693](https://github.com/IJHack/QtPass/pull/1693))
- Edits typed in the password dialog before the decrypt landed were silently
  discarded or overwritten; the dialog now stays inert until the content is
  in, and a failed decrypt shows the gpg error instead of closing the dialog
  [#1722](https://github.com/IJHack/QtPass/pull/1722) (ported from [#1690](https://github.com/IJHack/QtPass/pull/1690))
- Cancelling the first-run wizard quits instead of showing a half-configured
  window, and an accepted-but-invalid configuration re-asks instead of
  starting on a broken store [#1717](https://github.com/IJHack/QtPass/pull/1717) (ported from [#1689](https://github.com/IJHack/QtPass/pull/1689), [#1696](https://github.com/IJHack/QtPass/pull/1696))
- "Use Git" with no Git executable configured no longer wedges the command
  queue; delete, rename, insert, copy, init, pull and push fall back to plain
  filesystem operations with a status message instead of silently doing
  nothing [#1716](https://github.com/IJHack/QtPass/pull/1716) (ported from [#1691](https://github.com/IJHack/QtPass/pull/1691))
- A configured GPG home that no longer exists is ignored with a status message
  instead of making every gpg call fail with "No secret key" (the 1.7.0 test
  suite left its temporary keyring path in the live settings when `make check`
  ran as the user), closes [#1711](https://github.com/IJHack/QtPass/issues/1711) [#1741](https://github.com/IJHack/QtPass/pull/1741) (ported from [#1740](https://github.com/IJHack/QtPass/pull/1740))
- `make check` no longer kills the developer's own gpg-agent
  [#1739](https://github.com/IJHack/QtPass/pull/1739) (ported from [#1738](https://github.com/IJHack/QtPass/pull/1738))
- Ctrl-drag copying an entry onto a folder failed with "Copy failed" in the
  native (`gpg2`/`git`) backend because the folder path was handed to the file
  copy; the destination is now resolved like a move (`<folder>/<entry>.gpg`,
  no overwrite without force, never onto the entry itself)
  [#1748](https://github.com/IJHack/QtPass/pull/1748) (ported from [#1735](https://github.com/IJHack/QtPass/pull/1735))

## [1.8.0](https://github.com/IJHack/QtPass/tree/v1.8.0) (2026-09-13)

### New Features <!-- markdownlint-disable-line MD024 -->

- Built-in TOTP (RFC 6238): one-time passwords are now generated inside QtPass
  instead of shelling out to the `pass-otp` extension, so OTP works on every
  platform and with both the `pass` and direct `gpg2`/`git` backends. Store the
  configuration as an `otpauth://` URI in the `OTP` template field; bare
  `otpauth://` lines written by `pass-otp` are still read. The selected entry
  shows a live code with a copy button and a countdown, and
  SHA-1/SHA-256/SHA-512 plus Steam Guard codes are supported [#1625](https://github.com/IJHack/QtPass/pull/1625)
- Share submenu on folders: re-encrypt, export your public key, add
  recipients, and a "What is this?" explainer [#1144](https://github.com/IJHack/QtPass/pull/1144), [#1162](https://github.com/IJHack/QtPass/pull/1162),
  closes [#422](https://github.com/IJHack/QtPass/issues/422)
- Import GPG keys from file or clipboard via the Users dialog [#1170](https://github.com/IJHack/QtPass/pull/1170),
  closes [#1167](https://github.com/IJHack/QtPass/issues/1167)
- Process output panel (dockable) with command labels, colour-coded errors,
  auto-scroll with hysteresis and a 1000-line cap [#1172](https://github.com/IJHack/QtPass/pull/1172), [#1193](https://github.com/IJHack/QtPass/pull/1193),
  closes [#252](https://github.com/IJHack/QtPass/issues/252)
- "Open in browser" button for URL fields in the password panel [#1517](https://github.com/IJHack/QtPass/pull/1517),
  closes [#1516](https://github.com/IJHack/QtPass/issues/1516)
- Manual `SSH_AUTH_SOCK` override with `gpgconf` auto-probe fallback
  [#1438](https://github.com/IJHack/QtPass/pull/1438), closes [#543](https://github.com/IJHack/QtPass/issues/543)
- Opt-in content search across decrypted entries (regular expression)
- Multiple templates via `.templates` files, auto-applied to new entries,
  Ctrl+T cycles between them [#1141](https://github.com/IJHack/QtPass/pull/1141), [#1142](https://github.com/IJHack/QtPass/pull/1142), [#1143](https://github.com/IJHack/QtPass/pull/1143)
- Git options are stored per profile [#1140](https://github.com/IJHack/QtPass/pull/1140), closes [#112](https://github.com/IJHack/QtPass/issues/112)
- All fields of an entry can be edited, not only the password [#1138](https://github.com/IJHack/QtPass/pull/1138),
  closes [#132](https://github.com/IJHack/QtPass/issues/132)
- Status bar feedback while creating a profile [#1136](https://github.com/IJHack/QtPass/pull/1136), closes [#1034](https://github.com/IJHack/QtPass/issues/1034)

### Upgrade Notes <!-- markdownlint-disable-line MD024 -->

- OTP support is now on by default, so upgrading shows live one-time-password
  codes for entries that contain an `otpauth://` secret, even if you had it off
  before. The old setting only ever gated the Unix-only `pass-otp` extension,
  so its stored value was meaningless on Windows and macOS. To turn it off,
  uncheck **Enable one-time password (OTP) support** on the **Settings** tab of
  the configuration dialog; the choice is remembered and is not re-enabled on
  later launches. The upgrade changes only this setting — no stored passwords
  are read, rewritten, or re-encrypted.
- macOS: the release `.dmg` is not signed or notarized, and the Homebrew cask
  was disabled by Homebrew on 2026-09-01 for that reason. Install the `.dmg`
  from the GitHub release and clear the quarantine flag
  (`xattr -d com.apple.quarantine /Applications/QtPass.app`). Status and how
  to help: the [macOS page on qtpass.org](https://qtpass.org/macos) and [#1542](https://github.com/IJHack/QtPass/issues/1542).
- Windows: the installer is not code-signed; SmartScreen asks for
  _More info → Run anyway_ on first start [#1643](https://github.com/IJHack/QtPass/issues/1643).
- 31 single-variant locales were renamed to language-only codes (e.g.
  `ar_MA` → `ar`); Qt's locale fallback picks them up automatically
  [#1328](https://github.com/IJHack/QtPass/pull/1328), [#1350](https://github.com/IJHack/QtPass/pull/1350)

### Security <!-- markdownlint-disable-line MD024 -->

- Path-traversal hardening for new file, rename and drag-and-drop targets
  [#1464](https://github.com/IJHack/QtPass/pull/1464)
- `.gpg-id` is written with mode 0600 [#1465](https://github.com/IJHack/QtPass/pull/1465)
- URLs are HTML-escaped in the password panel [#1584](https://github.com/IJHack/QtPass/pull/1584)
- A TOTP shared secret is never rendered in cleartext, also when stored as an
  `OTP:` field, and Ctrl+C on an `otpauth://`-only entry no longer copies the
  seed [#1625](https://github.com/IJHack/QtPass/pull/1625)

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- ConfigDialog no longer silently corrupts saved settings [#1602](https://github.com/IJHack/QtPass/pull/1602)
- PasswordDialog: no content duplication or data loss on premature save
  [#1605](https://github.com/IJHack/QtPass/pull/1605)
- ImitatePass Git re-encryption used the wrong recipients and working
  directory, and its copy operation was broken [#1604](https://github.com/IJHack/QtPass/pull/1604)
- Executor could stall when a stdin-less command failed to start [#1606](https://github.com/IJHack/QtPass/pull/1606);
  crashed subprocesses no longer hang the UI [#1570](https://github.com/IJHack/QtPass/pull/1570)
- Use-after-free of the key-generation dialog pointer [#1603](https://github.com/IJHack/QtPass/pull/1603); keygen start
  failures are reported instead of hanging [#1599](https://github.com/IJHack/QtPass/pull/1599), closes [#1598](https://github.com/IJHack/QtPass/issues/1598)
- Clipboard autoclear kept tracking the right entry when navigating [#1607](https://github.com/IJHack/QtPass/pull/1607)
- The window follows light/dark theme switches at runtime (KDE day/night),
  including the toolbar, which Breeze kept in the previous theme
  [#1669](https://github.com/IJHack/QtPass/pull/1669), [#1661](https://github.com/IJHack/QtPass/pull/1661)
- A missing `qrencode` binary is reported instead of showing an empty QR
  dialog [#1659](https://github.com/IJHack/QtPass/pull/1659)
- Close button quits when hide-on-close is off and a tray icon is present
  [#1580](https://github.com/IJHack/QtPass/pull/1580)
- WSL: `wslpath` translation is a real call instead of a broken shell
  substitution [#1569](https://github.com/IJHack/QtPass/pull/1569), closes [#1509](https://github.com/IJHack/QtPass/issues/1509)
- Segfault chain on first launch (`focusInput` before init) [#1187](https://github.com/IJHack/QtPass/pull/1187)–[#1191](https://github.com/IJHack/QtPass/pull/1191)
- Process output panel obscured the central widget [#1192](https://github.com/IJHack/QtPass/pull/1192)
- Locale-aware `QTranslator::load()` so regional variants fall back correctly
  [#1362](https://github.com/IJHack/QtPass/pull/1362)
- Plural agreement in the grep status message [#1133](https://github.com/IJHack/QtPass/pull/1133), closes [#1042](https://github.com/IJHack/QtPass/issues/1042)
- Coverity and clang-tidy findings (one real bug, bulk modernize/performance)
  [#1096](https://github.com/IJHack/QtPass/pull/1096), [#1100](https://github.com/IJHack/QtPass/pull/1100), [#1432](https://github.com/IJHack/QtPass/pull/1432), [#1435](https://github.com/IJHack/QtPass/pull/1435)

### Code Quality (umbrella [#1508](https://github.com/IJHack/QtPass/issues/1508))

- Split the `Util` grab-bag into `PathValidator`, `SshAuthSock` and `TemplateIO`, and consolidated `StoreModel` drag-drop [#1514](https://github.com/IJHack/QtPass/issues/1514)
- Tightened the `Pass` interface: `beforeExecute()` hook, `Move`/`Copy` dedup, documented Grep regular-expression dialect, and `PassBackendFactory` [#1513](https://github.com/IJHack/QtPass/issues/1513)
- Decomposed `MainWindow` into `GrepSearchController`, `PasswordDisplayPanel`, a UI watchdog, and `StoreModel::rootIndexFor` [#1512](https://github.com/IJHack/QtPass/issues/1512)
- Introduced `AppSettings` + `SettingsSerializer` with a `QtPassSettings::load()`/`save()` facade, injected through the `Pass`/dialog layers; 70 dead getter/setter wrappers removed [#1511](https://github.com/IJHack/QtPass/issues/1511)
- P1 audit sweep: executor crash, StoreModel guard, `getKeysFromFile`, profile sort order, `reencryptPath` init [#1570](https://github.com/IJHack/QtPass/pull/1570), [#1571](https://github.com/IJHack/QtPass/pull/1571), [#1572](https://github.com/IJHack/QtPass/pull/1572)

### Tests <!-- markdownlint-disable-line MD024 -->

- Test suites grew from 11 to 24: widget tests for MainWindow, ConfigDialog,
  KeygenDialog, TrayIcon, UsersDialog, PasswordDisplayPanel, Import/Export key
  dialogs; unit suites for `Base32`, `TOTP`, `PassBackendFactory`, `UserInfo`,
  `ProfileInit`; GPG end-to-end coverage for multi-recipient encryption,
  per-folder re-encryption and the decrypt-and-edit GUI flow
- Tests run against an isolated settings directory instead of the user's live
  config [#1662](https://github.com/IJHack/QtPass/pull/1662)

### Localization

- 64 locales, 14 of them new since 1.7.0: Bengali, Hindi, Indonesian,
  Latvian, Lithuanian, Marathi, Persian, Punjabi, Slovenian, Swahili, Telugu,
  Thai, Urdu and Vietnamese. Most locales are complete apart from the strings
  added late in this cycle
- Hundreds of reviewer-driven corrections across sr_Cyrl, hu, cy, et, pl,
  zh_CN, gl, sv, nl and others; mnemonic and placeholder audit tooling added
- The strings added this cycle were pre-filled in 46 locales and left
  `unfinished` for native review on Weblate
  [#1665](https://github.com/IJHack/QtPass/pull/1665), [#1666](https://github.com/IJHack/QtPass/pull/1666), [#1667](https://github.com/IJHack/QtPass/pull/1667),
  [#1670](https://github.com/IJHack/QtPass/pull/1670)
- Weblate remains the place to translate: <https://hosted.weblate.org/projects/qtpass/>

### Build / CI

- macOS builds on Qt 6.11; Linux/Windows stay on Qt 6.8 LTS; Qt 5.15 still
  builds [#1600](https://github.com/IJHack/QtPass/pull/1600)
- Doxygen download resilient to doxygen.nl outages [#1538](https://github.com/IJHack/QtPass/pull/1538); zero-warning
  Doxygen enforced
- super-linter v8 (clang-format 21), commitlint, `.editorconfig`, REUSE
  compliance badge
- Dead Coverity integration removed [#1544](https://github.com/IJHack/QtPass/pull/1544)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.7.0...v1.8.0)

## [1.7.0](https://github.com/IJHack/QtPass/tree/v1.7.0) (2026-04-20)

- Qt 6.10 `beginFilterChange`/`endFilterChange` support [#1052](https://github.com/IJHack/QtPass/pull/1052)
- Spanish regional variants [#1040](https://github.com/IJHack/QtPass/pull/1040)
- More integration tests + CI GPG signing fix [#1059](https://github.com/IJHack/QtPass/pull/1059)
- Guard against out-of-bounds index in password character set [#1084](https://github.com/IJHack/QtPass/pull/1084)
- WSL case-insensitive path handling [#1065](https://github.com/IJHack/QtPass/pull/1065)
- Replace isDir/isFile bools with `ItemKind` enum in drag-and-drop [#1066](https://github.com/IJHack/QtPass/pull/1066)
- Redundant `as_const` cleanup [#1063](https://github.com/IJHack/QtPass/pull/1063)
- Reduced cyclomatic complexity in complex methods [#1055](https://github.com/IJHack/QtPass/pull/1055)
- Extract `isGrepHeaderLine` helper in pass.cpp [#1073](https://github.com/IJHack/QtPass/pull/1073)
- Rename single-letter parameters in `setLength`/`setPasswordCharTemplate` [#1086](https://github.com/IJHack/QtPass/pull/1086)
- Doxygen style standardized across headers and main.cpp [#1087](https://github.com/IJHack/QtPass/pull/1087)
- Stale `@todo` comments removed [#1081](https://github.com/IJHack/QtPass/pull/1081)
- Skill documentation for OpenCode/Claude agents [#1088](https://github.com/IJHack/QtPass/pull/1088)
- Translations updated (Swedish, Turkish, Ukrainian, Spanish)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.6.0...v1.7.0)

## [1.6.0](https://github.com/IJHack/QtPass/tree/v1.6.0) (2026-04-13)

### Highlights

- Auto-detect Git in existing password-store [#804](https://github.com/IJHack/QtPass/pull/804)
- Use ed25519 for GPG key generation when available [#790](https://github.com/IJHack/QtPass/pull/790)
- Improved GPG key parsing with new `gpgkeystate` module

### New Features <!-- markdownlint-disable-line MD024 -->

- Added auto-detect Git in existing password-store
- Use ed25519 (ECC) for GPG key generation when GPG supports it
- Added compile_commands.json generation script for IDE tooling

### Improvements

- Improved GPG key parsing with new `gpgkeystate` module [#979](https://github.com/IJHack/QtPass/pull/979)
- Improved WSL path handling for gpgconf resolution
- Re-encryption security improvements [#815](https://github.com/IJHack/QtPass/issues/815)
- Kill stale GPG agents before key generation [#815](https://github.com/IJHack/QtPass/issues/815)
- Consolidated release scripts into `scripts/` folder
- UsersDialog performance optimizations [#977](https://github.com/IJHack/QtPass/pull/977)

### Bugfixes <!-- markdownlint-disable-line MD024 -->

- Fixed path separator check in gpgconf resolution
- Fixed .gpg-id path construction for cross-platform [#780](https://github.com/IJHack/QtPass/issues/780)
- Fixed re-encryption security issues
- Fixed GPG key generation timeout handling [#815](https://github.com/IJHack/QtPass/issues/815)
- Fixed clipboard history password exclusion [#970](https://github.com/IJHack/QtPass/pull/970)
- Fixed transparent context menu in dark mode [#967](https://github.com/IJHack/QtPass/pull/967)
- Fixed window positioning with window manager [#947](https://github.com/IJHack/QtPass/pull/947)
- Fixed theme colors for button icons [#949](https://github.com/IJHack/QtPass/pull/949)
- Fixed hardcoded black text in dark mode [#946](https://github.com/IJHack/QtPass/pull/946)

### Testing

- Added `gpgkeystate` test suite (8 test suites total) [#979](https://github.com/IJHack/QtPass/pull/979)
- Added GPG colon output fixtures
- Improved test assertions and coverage [#978](https://github.com/IJHack/QtPass/pull/978), [#981](https://github.com/IJHack/QtPass/pull/981), [#982](https://github.com/IJHack/QtPass/pull/982)

### Documentation & Maintenance

- Added AGENTS.md for AI agent guidance
- Added security policy (SECURITY.md)
- Extensive doxygen documentation improvements
- CI/CD improvements and optimizations

### Localization <!-- markdownlint-disable-line MD024 -->

- Updated translations via Weblate

### Release, CI and Maintenance

- Consolidated release scripts into `scripts/` folder
- Added compile_commands.json generation script
- Extensive code quality improvements via AI-assisted review
- CI/CD workflow optimizations

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.5.1...v1.6.0)

## [1.5.1](https://github.com/IJHack/QtPass/tree/v1.5.1) (2026-03-22)

### Fixes

- Fixed crash on Wayland when screenAt() returns null [#706](https://github.com/IJHack/QtPass/issues/706), [#663](https://github.com/IJHack/QtPass/issues/663)
- Fixed CLI arguments being parsed as password search [#652](https://github.com/IJHack/QtPass/issues/652)
- Fixed OTP error handling with better messages and pass-otp availability check [#677](https://github.com/IJHack/QtPass/issues/677)
- Fixed window icon not showing on dialog boxes [#671](https://github.com/IJHack/QtPass/issues/671)
- Fixed Slovak translation GPG keygen script [#667](https://github.com/IJHack/QtPass/issues/667)
- Suppressed qApp deprecation warnings on Qt6

## [1.5.0](https://github.com/IJHack/QtPass/tree/v1.5.0) (2026-03-21)

### Highlights <!-- markdownlint-disable-line MD024 -->

- `1.5.0` release metadata and packaging preparation across the desktop app, installer, and CI configuration.
- Windows release pipeline reliability improvements for AppVeyor and Inno Setup packaging.
- Modernized C++/Qt build pipeline with clang-tidy and wider lint/test hardening.

### Fixes & Improvements

- Fixed profile handling issues in Qt6 compatibility scenarios and improved profile selection behavior [#681](https://github.com/IJHack/QtPass/pull/681), [#695](https://github.com/IJHack/QtPass/pull/695).
- Preserved existing application behavior when launching `qtpass` without parameters [#704](https://github.com/IJHack/QtPass/pull/704).
- Removed a regression where gpg_id comments could be altered [#658](https://github.com/IJHack/QtPass/pull/658).
- Added missing include path fixes and small reliability hardening in core code paths [#690](https://github.com/IJHack/QtPass/pull/690), [#716](https://github.com/IJHack/QtPass/pull/716).

### Release, CI and Maintenance <!-- markdownlint-disable-line MD024 -->

- Added/updated PublicCode and CI workflows, including release-time validation and action upgrades [#701](https://github.com/IJHack/QtPass/pull/701), [#709](https://github.com/IJHack/QtPass/pull/709), [#710](https://github.com/IJHack/QtPass/pull/710), [#711](https://github.com/IJHack/QtPass/pull/711), [#712](https://github.com/IJHack/QtPass/pull/712).
- Completed the AppVeyor/Inno Setup modernization and packaging updates [#722](https://github.com/IJHack/QtPass/pull/722).
- Updated readme status badges and branch links to current workflow targets [#724](https://github.com/IJHack/QtPass/pull/724).

### Localization <!-- markdownlint-disable-line MD024 -->

- Synchronised a large set of translation updates through Weblate and translation automation to improve language coverage and keep localization current [#659](https://github.com/IJHack/QtPass/pull/659), [#664](https://github.com/IJHack/QtPass/pull/664), [#666](https://github.com/IJHack/QtPass/pull/666), [#669](https://github.com/IJHack/QtPass/pull/669), [#670](https://github.com/IJHack/QtPass/pull/670), [#673](https://github.com/IJHack/QtPass/pull/673), [#676](https://github.com/IJHack/QtPass/pull/676), [#685](https://github.com/IJHack/QtPass/pull/685), [#689](https://github.com/IJHack/QtPass/pull/689), [#691](https://github.com/IJHack/QtPass/pull/691), [#699](https://github.com/IJHack/QtPass/pull/699), [#702](https://github.com/IJHack/QtPass/pull/702), [#703](https://github.com/IJHack/QtPass/pull/703), [#707](https://github.com/IJHack/QtPass/pull/707), [#713](https://github.com/IJHack/QtPass/pull/713), [#723](https://github.com/IJHack/QtPass/pull/723). <!-- markdownlint-disable-line MD013 -->

**New Contributors**

- @Vascom made their first contribution in [#656](https://github.com/IJHack/QtPass/pull/656).
- @shemeshg made their first contribution in [#658](https://github.com/IJHack/QtPass/pull/658).
- @ruimaciel made their first contribution in [#672](https://github.com/IJHack/QtPass/pull/672).
- @vdchuyen made their first contribution in [#680](https://github.com/IJHack/QtPass/pull/680).
- @souk4711 made their first contribution in [#681](https://github.com/IJHack/QtPass/pull/681).
- @principis made their first contribution in [#690](https://github.com/IJHack/QtPass/pull/690).
- @stkw0 made their first contribution in [#695](https://github.com/IJHack/QtPass/pull/695).
- @publiccode-pr-bot made their first contribution in [#701](https://github.com/IJHack/QtPass/pull/701).
- @transifex-integration[bot] made their first contribution in [#698](https://github.com/IJHack/QtPass/pull/698).
- @basil made their first contribution in [#704](https://github.com/IJHack/QtPass/pull/704).
- @dependabot[bot] made their first contribution in [#709](https://github.com/IJHack/QtPass/pull/709).

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.4.0...v1.5.0)

## [v1.4.0](https://github.com/IJHack/QtPass/tree/v1.4.0) (2023-09-17)

[Full Changelog](https://github.com/IJHack/QtPass/compare/1.4.0-rc2...v1.4.0)

**Fixed bugs:**

- Update site to reflect new brew command syntax [\#601](https://github.com/IJHack/QtPass/issues/601)
- QtPass - not asking for password [\#585](https://github.com/IJHack/QtPass/issues/585)
- Missing menu [\#574](https://github.com/IJHack/QtPass/issues/574)

**Merged pull requests:**

- Initial Korean from Weblate [\#655](https://github.com/IJHack/QtPass/pull/655) ([annejan](https://github.com/annejan))
- Natural language fixes [\#654](https://github.com/IJHack/QtPass/pull/654) ([annejan](https://github.com/annejan))
- Translations update from Hosted Weblate [\#650](https://github.com/IJHack/QtPass/pull/650) ([weblate](https://github.com/weblate))
- Added Serbian and Estonian to project file [\#649](https://github.com/IJHack/QtPass/pull/649) ([annejan](https://github.com/annejan))
- Translations update from Hosted Weblate [\#648](https://github.com/IJHack/QtPass/pull/648) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#647](https://github.com/IJHack/QtPass/pull/647) ([weblate](https://github.com/weblate))
- Version bump and cleanup [\#646](https://github.com/IJHack/QtPass/pull/646) ([annejan](https://github.com/annejan))

## [1.4.0-rc2](https://github.com/IJHack/QtPass/tree/1.4.0-rc2) (2023-08-31)

[Full Changelog](https://github.com/IJHack/QtPass/compare/1.4.0-rc1...1.4.0-rc2)

**Fixed bugs:**

- OTP function stopped working [\#630](https://github.com/IJHack/QtPass/issues/630)
- Cannot decrypt own passwords; No secret key [\#580](https://github.com/IJHack/QtPass/issues/580)
- gpg not found on macOS [\#575](https://github.com/IJHack/QtPass/issues/575)
- Installation is failed using latest Homebrew in macOS [\#564](https://github.com/IJHack/QtPass/issues/564)
- Deleting a directory sometimes deletes the entire password store including Git repositories [\#556](https://github.com/IJHack/QtPass/issues/556)

**Closed issues:**

- \[Windows\] Git repository not working [\#638](https://github.com/IJHack/QtPass/issues/638)
- support `PASSWORD_STORE_SIGNING_KEY` with profiles [\#624](https://github.com/IJHack/QtPass/issues/624)
- Support multiple branches via "Profiles" feature [\#545](https://github.com/IJHack/QtPass/issues/545)

**Merged pull requests:**

- clang-format -i src/\*.cpp src/\*.h [\#645](https://github.com/IJHack/QtPass/pull/645) ([annejan](https://github.com/annejan))
- Translations update from Hosted Weblate [\#644](https://github.com/IJHack/QtPass/pull/644) ([weblate](https://github.com/weblate))
- Fix taborder and add buddies in keygen dialog [\#643](https://github.com/IJHack/QtPass/pull/643) ([svuorela](https://github.com/svuorela))
- Restore licensing info for QProgressIndicator [\#642](https://github.com/IJHack/QtPass/pull/642) ([svuorela](https://github.com/svuorela))
- Clazy cleanup and other minor fixes [\#641](https://github.com/IJHack/QtPass/pull/641) ([svuorela](https://github.com/svuorela))
- fix the unintended "running" of the entropy window in the keygen dial… [\#640](https://github.com/IJHack/QtPass/pull/640) ([lherschi](https://github.com/lherschi))
- Translations update from Hosted Weblate [\#636](https://github.com/IJHack/QtPass/pull/636) ([weblate](https://github.com/weblate))
- Add pass store signing key feature [\#634](https://github.com/IJHack/QtPass/pull/634) ([timegrid](https://github.com/timegrid))
- Translations update from Hosted Weblate [\#633](https://github.com/IJHack/QtPass/pull/633) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#632](https://github.com/IJHack/QtPass/pull/632) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#629](https://github.com/IJHack/QtPass/pull/629) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#628](https://github.com/IJHack/QtPass/pull/628) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#627](https://github.com/IJHack/QtPass/pull/627) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#626](https://github.com/IJHack/QtPass/pull/626) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#622](https://github.com/IJHack/QtPass/pull/622) ([weblate](https://github.com/weblate))
- markdownlint --fix && textlint --fix [\#621](https://github.com/IJHack/QtPass/pull/621) ([annejan](https://github.com/annejan))
- Document "Using profiles" [\#619](https://github.com/IJHack/QtPass/pull/619) ([buepro](https://github.com/buepro))
- Translations update from Hosted Weblate [\#618](https://github.com/IJHack/QtPass/pull/618) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#617](https://github.com/IJHack/QtPass/pull/617) ([weblate](https://github.com/weblate))
- super-linter ENV variables in shared location for local and automated [\#616](https://github.com/IJHack/QtPass/pull/616) ([annejan](https://github.com/annejan))
- fix bug =\> clipboard was not cleared when using primary selection [\#615](https://github.com/IJHack/QtPass/pull/615) ([pythcoiner](https://github.com/pythcoiner))
- Translations update from Hosted Weblate [\#614](https://github.com/IJHack/QtPass/pull/614) ([weblate](https://github.com/weblate))
- Translations update from Hosted Weblate [\#613](https://github.com/IJHack/QtPass/pull/613) ([weblate](https://github.com/weblate))
- Removed travis \(no longer free\) and lgtm \(migrated to GitHub\) [\#612](https://github.com/IJHack/QtPass/pull/612) ([annejan](https://github.com/annejan))
- Translations update from Hosted Weblate [\#611](https://github.com/IJHack/QtPass/pull/611) ([weblate](https://github.com/weblate))
- Super Linter added and fixing findings [\#610](https://github.com/IJHack/QtPass/pull/610) ([annejan](https://github.com/annejan))
- New Transifex integration yml [\#609](https://github.com/IJHack/QtPass/pull/609) ([annejan](https://github.com/annejan))
- Install QT in codeql workflow [\#608](https://github.com/IJHack/QtPass/pull/608) ([annejan](https://github.com/annejan))
- Translations update from Hosted Weblate [\#607](https://github.com/IJHack/QtPass/pull/607) ([weblate](https://github.com/weblate))
- Translation cleanup [\#606](https://github.com/IJHack/QtPass/pull/606) ([annejan](https://github.com/annejan))
- translations updated [\#605](https://github.com/IJHack/QtPass/pull/605) ([annejan](https://github.com/annejan))
- Fix accidental deletion of entire passwordstore [\#604](https://github.com/IJHack/QtPass/pull/604) ([FSMaxB](https://github.com/FSMaxB))
- Add more options for the password displaying [\#587](https://github.com/IJHack/QtPass/pull/587) ([l3u](https://github.com/l3u))
- Delete context menu after exec [\#578](https://github.com/IJHack/QtPass/pull/578) ([fasked](https://github.com/fasked))
- Translations update from Hosted Weblate [\#576](https://github.com/IJHack/QtPass/pull/576) ([weblate](https://github.com/weblate))

## [1.4.0-rc1](https://github.com/IJHack/QtPass/tree/1.4.0-rc1) (2021-09-22)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.3.2...1.4.0-rc1)

**Implemented enhancements:**

- Set correct WM_CLASS for the qr-code popup [\#506](https://github.com/IJHack/QtPass/issues/506)

**Fixed bugs:**

- QtPass does not detect current $GNUPGHOME and causes it to fail decryption [\#569](https://github.com/IJHack/QtPass/issues/569)
- \<tt\> ... \</tt\> included in password text [\#542](https://github.com/IJHack/QtPass/issues/542)
- Markup tags are left in password and clipboard [\#533](https://github.com/IJHack/QtPass/issues/533)
- Renaming passwords and directories fail [\#487](https://github.com/IJHack/QtPass/issues/487)
- Will not run on Windows 10 1903 b18362.418 [\#486](https://github.com/IJHack/QtPass/issues/486)

**Closed issues:**

- Hide results on search [\#551](https://github.com/IJHack/QtPass/issues/551)
- QtPass 1.3.2 freezes on macOS 10.15.6 when trying to display password [\#544](https://github.com/IJHack/QtPass/issues/544)
- Icons are blurry when fractional scaling is enabled [\#525](https://github.com/IJHack/QtPass/issues/525)
- \[Request\] clear search password when change profile [\#524](https://github.com/IJHack/QtPass/issues/524)
- Copying not possible on Ubuntu 20.04 [\#521](https://github.com/IJHack/QtPass/issues/521)
- UI can't handle passwords with periods in their name [\#520](https://github.com/IJHack/QtPass/issues/520)
- Display passwords in mono space font [\#514](https://github.com/IJHack/QtPass/issues/514)
- QtPass 1.3.2 for Ubuntu 19.10 \(eoan\) [\#512](https://github.com/IJHack/QtPass/issues/512)
- Default password visibility [\#511](https://github.com/IJHack/QtPass/issues/511)
- Consider mentioning export abilities in migration docs, if any are present [\#505](https://github.com/IJHack/QtPass/issues/505)
- Enable out-of-source \(shadow\) builds. [\#501](https://github.com/IJHack/QtPass/issues/501)
- password visibility can't be fully hidden [\#496](https://github.com/IJHack/QtPass/issues/496)
- Translations need updating and checking [\#488](https://github.com/IJHack/QtPass/issues/488)
- Frontend doesn't work well with HiDPI screen [\#464](https://github.com/IJHack/QtPass/issues/464)
- How to let QtPass use the real "pass" on windows [\#458](https://github.com/IJHack/QtPass/issues/458)
- Fresh install of Antergos with Deepin - High DPI scaling is not working [\#417](https://github.com/IJHack/QtPass/issues/417)
- Strange behavior when clearing filter [\#402](https://github.com/IJHack/QtPass/issues/402)
- Tray icon remains after quitting program [\#401](https://github.com/IJHack/QtPass/issues/401)
- QtPass doesn't work will pass in WSL [\#375](https://github.com/IJHack/QtPass/issues/375)
- UI is blurry on HiDPI screens on macOS \(retina\) since 1.2.x [\#355](https://github.com/IJHack/QtPass/issues/355)
- No prompt for passphrase for Git key on windows. [\#317](https://github.com/IJHack/QtPass/issues/317)
- Config dialog's Password Generation field got crowded between 1.1.3 and 1.1.6 [\#278](https://github.com/IJHack/QtPass/issues/278)

**Merged pull requests:**

- Translations update from Weblate [\#573](https://github.com/IJHack/QtPass/pull/573) ([weblate](https://github.com/weblate))
- Fix keys created/expires dates in the users dialog window \(fix: 571\) [\#572](https://github.com/IJHack/QtPass/pull/572) ([nfetisov](https://github.com/nfetisov))
- Correct a typo in pass.cpp [\#570](https://github.com/IJHack/QtPass/pull/570) ([felixonmars](https://github.com/felixonmars))
- Fix installation instructions in README.md [\#565](https://github.com/IJHack/QtPass/pull/565) ([kawarimidoll](https://github.com/kawarimidoll))
- Translations update from Weblate [\#563](https://github.com/IJHack/QtPass/pull/563) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#562](https://github.com/IJHack/QtPass/pull/562) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#560](https://github.com/IJHack/QtPass/pull/560) ([weblate](https://github.com/weblate))
- Keep suffices when moving \(to\) a directory while imitiating pass [\#559](https://github.com/IJHack/QtPass/pull/559) ([ichthyosaurus](https://github.com/ichthyosaurus))
- Explicitly only remove ".gpg" when renaming files [\#558](https://github.com/IJHack/QtPass/pull/558) ([ichthyosaurus](https://github.com/ichthyosaurus))
- Translations update from Weblate [\#554](https://github.com/IJHack/QtPass/pull/554) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#553](https://github.com/IJHack/QtPass/pull/553) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#552](https://github.com/IJHack/QtPass/pull/552) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#548](https://github.com/IJHack/QtPass/pull/548) ([weblate](https://github.com/weblate))
- Move MainWindow to the screen the cursor is on [\#547](https://github.com/IJHack/QtPass/pull/547) ([inhinias](https://github.com/inhinias))
- Translations update from Weblate [\#541](https://github.com/IJHack/QtPass/pull/541) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#535](https://github.com/IJHack/QtPass/pull/535) ([weblate](https://github.com/weblate))
- Fix issues with renaming passwords and moving folders [\#532](https://github.com/IJHack/QtPass/pull/532) ([ChaoticEnigma](https://github.com/ChaoticEnigma))
- Translations update from Weblate [\#531](https://github.com/IJHack/QtPass/pull/531) ([weblate](https://github.com/weblate))
- Translations update from Weblate [\#530](https://github.com/IJHack/QtPass/pull/530) ([weblate](https://github.com/weblate))
- Clear search on profile change [\#529](https://github.com/IJHack/QtPass/pull/529) ([cmol](https://github.com/cmol))
- \#514 Show password with a monospace font [\#528](https://github.com/IJHack/QtPass/pull/528) ([cmol](https://github.com/cmol))
- Update minimum Qt version [\#527](https://github.com/IJHack/QtPass/pull/527) ([cmol](https://github.com/cmol))
- Fix blurry icons when fractional scaling is enabled [\#526](https://github.com/IJHack/QtPass/pull/526) ([mthw0](https://github.com/mthw0))
- Spelling: Git pull, Git push [\#516](https://github.com/IJHack/QtPass/pull/516) ([comradekingu](https://github.com/comradekingu))
- Enable Ubuntu, Windows and macOS based builds for CI [\#508](https://github.com/IJHack/QtPass/pull/508) ([boppybibbles](https://github.com/boppybibbles))
- Enable out-of-source build [\#503](https://github.com/IJHack/QtPass/pull/503) ([boppybibbles](https://github.com/boppybibbles))
- Use new stable version of `install-qt-action`. [\#502](https://github.com/IJHack/QtPass/pull/502) ([boppybibbles](https://github.com/boppybibbles))
- Don't base pass-otp availability decision on hardcoded /usr/lib [\#499](https://github.com/IJHack/QtPass/pull/499) ([nh2](https://github.com/nh2))
- Spelling: Search for users, , [\#495](https://github.com/IJHack/QtPass/pull/495) ([comradekingu](https://github.com/comradekingu))
- Spelling: Keylist missing, Could not fetch, GPG [\#493](https://github.com/IJHack/QtPass/pull/493) ([comradekingu](https://github.com/comradekingu))
- Spelling: Git, GPG, PWGen, etc. [\#492](https://github.com/IJHack/QtPass/pull/492) ([comradekingu](https://github.com/comradekingu))
- Don't use a deprecated method [\#491](https://github.com/IJHack/QtPass/pull/491) ([amarsman](https://github.com/amarsman))
- Issue \#402: 'deselect\(\)' on clearing filter [\#490](https://github.com/IJHack/QtPass/pull/490) ([petr-nehez](https://github.com/petr-nehez))

## [v1.3.2](https://github.com/IJHack/QtPass/tree/v1.3.2) (2019-10-09)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.3.1...v1.3.2)

**Fixed bugs:**

- QtPass could not run on Windows7 thin [\#485](https://github.com/IJHack/QtPass/issues/485)
- Segfault on application startup \(macOS\) [\#481](https://github.com/IJHack/QtPass/issues/481)
- Application crashes on empty password store [\#466](https://github.com/IJHack/QtPass/issues/466)
- App is completely broken [\#423](https://github.com/IJHack/QtPass/issues/423)

**Closed issues:**

- Edit window on Gnome has no padding around [\#484](https://github.com/IJHack/QtPass/issues/484)
- Buttons width on RHEL 8 [\#483](https://github.com/IJHack/QtPass/issues/483)
- `Start minimized' no longer works [\#471](https://github.com/IJHack/QtPass/issues/471)
- Editor doesn't wait for PGP key to decrypt [\#470](https://github.com/IJHack/QtPass/issues/470)
- v1.3.0 Data Not Showing [\#465](https://github.com/IJHack/QtPass/issues/465)
- Hangs on macOS after Security Update 2019-003 10.12.6 [\#461](https://github.com/IJHack/QtPass/issues/461)
- No public key [\#308](https://github.com/IJHack/QtPass/issues/308)

**Merged pull requests:**

- Don't call QtPass::setup\(\) from QtPass class constructor \(should fix \#466\) [\#482](https://github.com/IJHack/QtPass/pull/482) ([maciejsszmigiero](https://github.com/maciejsszmigiero))

## [v1.3.1](https://github.com/IJHack/QtPass/tree/v1.3.1) (2019-10-01)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.3.0...v1.3.1)

**Implemented enhancements:**

- Renaming password [\#463](https://github.com/IJHack/QtPass/issues/463)
- \[Feature Request\] Edit main title field [\#446](https://github.com/IJHack/QtPass/issues/446)

**Fixed bugs:**

- build: dependency issue [\#467](https://github.com/IJHack/QtPass/issues/467)
- is running but no GUI [\#451](https://github.com/IJHack/QtPass/issues/451)

**Closed issues:**

- Additional lines \(notes\) are not shown [\#474](https://github.com/IJHack/QtPass/issues/474)
- Bundle ID is literally `$(PRODUCT_BUNDLE_IDENTIFIER)` [\#448](https://github.com/IJHack/QtPass/issues/448)

**Merged pull requests:**

- Add license scan report and status [\#480](https://github.com/IJHack/QtPass/pull/480) ([fossabot](https://github.com/fossabot))
- Build tooling related fixes [\#479](https://github.com/IJHack/QtPass/pull/479) ([maciejsszmigiero](https://github.com/maciejsszmigiero))
- Add missing overrides [\#478](https://github.com/IJHack/QtPass/pull/478) ([amarsman](https://github.com/amarsman))
- Main window entry details improvements [\#477](https://github.com/IJHack/QtPass/pull/477) ([maciejsszmigiero](https://github.com/maciejsszmigiero))
- Fix HTML links color and NL translation building error [\#476](https://github.com/IJHack/QtPass/pull/476) ([a-andreyev](https://github.com/a-andreyev))
- Restore directories-first order of passwords tree view on non-Mac platforms [\#475](https://github.com/IJHack/QtPass/pull/475) ([maciejsszmigiero](https://github.com/maciejsszmigiero))
- Add missing finishedShow\(\) signal connection in PasswordDialog constructor \(fixes the "Edit password" function\) [\#473](https://github.com/IJHack/QtPass/pull/473) ([maciejsszmigiero](https://github.com/maciejsszmigiero))
- Sorted profiles dropdown as in \#404 [\#472](https://github.com/IJHack/QtPass/pull/472) ([Noettore](https://github.com/Noettore))
- Add support for passwords and directories renaming as requested in \#463 [\#469](https://github.com/IJHack/QtPass/pull/469) ([Noettore](https://github.com/Noettore))
- Fix missing app ID and icon on Wayland. [\#468](https://github.com/IJHack/QtPass/pull/468) ([lightbulbjim](https://github.com/lightbulbjim))

## [v1.3.0](https://github.com/IJHack/QtPass/tree/v1.3.0) (2019-08-20)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.2.3...v1.3.0)

**Implemented enhancements:**

- Localization makes commits absolutely unreadable [\#405](https://github.com/IJHack/QtPass/issues/405)
- Add otp \(two factor authentication\) support [\#327](https://github.com/IJHack/QtPass/issues/327)
- Open specific entry from command-line parameter [\#32](https://github.com/IJHack/QtPass/issues/32)

**Fixed bugs:**

- Windows sigsev issues [\#326](https://github.com/IJHack/QtPass/issues/326)
- Access to the / \(root\) directory form within the application window on macOS [\#302](https://github.com/IJHack/QtPass/issues/302)
- PRNG seeding is done totally wrong [\#238](https://github.com/IJHack/QtPass/issues/238)
- Context menu on transparent fields is transparent too . . [\#227](https://github.com/IJHack/QtPass/issues/227)

**Closed issues:**

- various issues with Info.plist file on macOS [\#457](https://github.com/IJHack/QtPass/issues/457)
- Can not add new passwords for some reason [\#454](https://github.com/IJHack/QtPass/issues/454)
- GnuPG not found on Linux Mint [\#433](https://github.com/IJHack/QtPass/issues/433)
- How to clean up the app [\#429](https://github.com/IJHack/QtPass/issues/429)
- LAN sync request [\#427](https://github.com/IJHack/QtPass/issues/427)
- Profiles can not be removed [\#415](https://github.com/IJHack/QtPass/issues/415)
- Compilation error in \(K\)Ubuntu 16.04.5 with sources tar.gz from version 1.2.3 [\#408](https://github.com/IJHack/QtPass/issues/408)
- Prevent from removing whole password-store directory and hidden directories and files [\#400](https://github.com/IJHack/QtPass/issues/400)
- Version information string/s [\#398](https://github.com/IJHack/QtPass/issues/398)
- We should select a C++ std too [\#372](https://github.com/IJHack/QtPass/issues/372)
- We should select a minimum Qt version [\#371](https://github.com/IJHack/QtPass/issues/371)
- Problem with GNUpg not found on macOS [\#362](https://github.com/IJHack/QtPass/issues/362)
- Compiling for Linux Mint 18 Ubuntu 16 [\#357](https://github.com/IJHack/QtPass/issues/357)
- make qtpass portable in windows [\#356](https://github.com/IJHack/QtPass/issues/356)
- Unable to see main application window \(applicationn runs minimized to tray only\) [\#286](https://github.com/IJHack/QtPass/issues/286)
- Startup variables and parameters [\#212](https://github.com/IJHack/QtPass/issues/212)
- \[macOS\] Password input dialog suddenly stopped popping up [\#191](https://github.com/IJHack/QtPass/issues/191)
- MainWindow is a giant monolithic mess [\#107](https://github.com/IJHack/QtPass/issues/107)

**Merged pull requests:**

- Use key fingerprint as ID instead of “long” ID. [\#452](https://github.com/IJHack/QtPass/pull/452) ([Natureshadow](https://github.com/Natureshadow))
- Typo: dialogue to dialogue. [\#444](https://github.com/IJHack/QtPass/pull/444) ([georgjaehnig](https://github.com/georgjaehnig))
- Scripts and logic specific to Windows Store releases [\#439](https://github.com/IJHack/QtPass/pull/439) ([rdoeffinger](https://github.com/rdoeffinger))
- For config check, check that the selected binary is available. [\#438](https://github.com/IJHack/QtPass/pull/438) ([rdoeffinger](https://github.com/rdoeffinger))
- Fix character encoding issues for non-UTF-8 locales. [\#435](https://github.com/IJHack/QtPass/pull/435) ([rdoeffinger](https://github.com/rdoeffinger))
- Fixes and improvements for config dialog [\#432](https://github.com/IJHack/QtPass/pull/432) ([rdoeffinger](https://github.com/rdoeffinger))
- Support for using WSL binaries on Windows [\#431](https://github.com/IJHack/QtPass/pull/431) ([rdoeffinger](https://github.com/rdoeffinger))
- Bugfixes and Windows compatibility improvements [\#430](https://github.com/IJHack/QtPass/pull/430) ([mrsch](https://github.com/mrsch))
- Semi-automatic code cleanup [\#425](https://github.com/IJHack/QtPass/pull/425) ([annejan](https://github.com/annejan))
- Update to prevent the installer requesting admin [\#424](https://github.com/IJHack/QtPass/pull/424) ([hughwilliams94](https://github.com/hughwilliams94))
- Display passwords as QR codes [\#421](https://github.com/IJHack/QtPass/pull/421) ([frawi](https://github.com/frawi))
- Tested working on macOS HS with pinentry-mac [\#419](https://github.com/IJHack/QtPass/pull/419) ([riccardocossu](https://github.com/riccardocossu))
- Dutch \(nl\) translation improvements [\#418](https://github.com/IJHack/QtPass/pull/418) ([equaeghe](https://github.com/equaeghe))
- Bugfixes [\#413](https://github.com/IJHack/QtPass/pull/413) ([rdoeffinger](https://github.com/rdoeffinger))
- pwgen: fix inverted "Generate ... less secure passwords" checkbox [\#409](https://github.com/IJHack/QtPass/pull/409) ([ahippo](https://github.com/ahippo))
- Continuing refactoring [\#407](https://github.com/IJHack/QtPass/pull/407) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- \#390 make box checked when opening a folder users panel [\#403](https://github.com/IJHack/QtPass/pull/403) ([kenji21](https://github.com/kenji21))

## [v1.2.3](https://github.com/IJHack/QtPass/tree/v1.2.3) (2018-06-04)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.2.2...v1.2.3)

**Closed issues:**

- Consider repology badges [\#396](https://github.com/IJHack/QtPass/issues/396)
- Unable to create new password [\#391](https://github.com/IJHack/QtPass/issues/391)
- Duplicate prefix in installation of tests directory in v1.2.2. [\#389](https://github.com/IJHack/QtPass/issues/389)
- Compilation error on FreeBSD member access into incomplete type [\#388](https://github.com/IJHack/QtPass/issues/388)
- No icons on macOS [\#377](https://github.com/IJHack/QtPass/issues/377)

**Merged pull requests:**

- Add support for OTP code generation on Linux as requested in \#327 [\#394](https://github.com/IJHack/QtPass/pull/394) ([Noettore](https://github.com/Noettore))
- Revert scroll bar changes [\#393](https://github.com/IJHack/QtPass/pull/393) ([destanyol](https://github.com/destanyol))
- Fix High Dpi Support. Works now under Windows and KDE/Plasma. [\#392](https://github.com/IJHack/QtPass/pull/392) ([hgraeber](https://github.com/hgraeber))

## [v1.2.2](https://github.com/IJHack/QtPass/tree/v1.2.2) (2018-05-07)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.2.1...v1.2.2)

**Implemented enhancements:**

- Cleaning \#includes [\#364](https://github.com/IJHack/QtPass/pull/364) ([FiloSpaTeam](https://github.com/FiloSpaTeam))

**Fixed bugs:**

- Insecure Password Generation [\#338](https://github.com/IJHack/QtPass/issues/338)
- Clipboard clearing timer is not reset when new passwords are copied to the clipboard [\#309](https://github.com/IJHack/QtPass/issues/309)
- Removal of files outside of password-store [\#300](https://github.com/IJHack/QtPass/issues/300)
- Some fixes and refactoring. [\#376](https://github.com/IJHack/QtPass/pull/376) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Fix & make clearClipboard more robust [\#359](https://github.com/IJHack/QtPass/pull/359) ([lukedirtwalker](https://github.com/lukedirtwalker))

**Closed issues:**

- Multiple question marks while trying to delete password [\#385](https://github.com/IJHack/QtPass/issues/385)
- No button icons and text in "menu bar" [\#383](https://github.com/IJHack/QtPass/issues/383)
- Cannot add a new password [\#380](https://github.com/IJHack/QtPass/issues/380)
- Tiny bit of regression [\#379](https://github.com/IJHack/QtPass/issues/379)
- Running qtPass remotelly not prompting for the GPG key passphrasse [\#374](https://github.com/IJHack/QtPass/issues/374)
- Entire program is huge on High DPI screen on Linux [\#369](https://github.com/IJHack/QtPass/issues/369)
- Two new issues since latest refactoring [\#368](https://github.com/IJHack/QtPass/issues/368)
- Chocolatey package outdated [\#366](https://github.com/IJHack/QtPass/issues/366)
- How do I change the language ? [\#352](https://github.com/IJHack/QtPass/issues/352)
- Parallel make issue in qtpass-1.2.1: ld: cannot find -lqtpass [\#350](https://github.com/IJHack/QtPass/issues/350)
- "copy" icon has disappeared in v1.2.1 [\#344](https://github.com/IJHack/QtPass/issues/344)
- No password entry prompt [\#343](https://github.com/IJHack/QtPass/issues/343)
- Can't install on macOS Sierra [\#337](https://github.com/IJHack/QtPass/issues/337)
- No icon on macOS [\#333](https://github.com/IJHack/QtPass/issues/333)
- Font and spacing used for URL links on right in main window absurdly large [\#329](https://github.com/IJHack/QtPass/issues/329)
- QtPass don't display all lines with templates [\#273](https://github.com/IJHack/QtPass/issues/273)

**Merged pull requests:**

- 2 simple fixes [\#386](https://github.com/IJHack/QtPass/pull/386) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Should fix \#383 [\#384](https://github.com/IJHack/QtPass/pull/384) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Move connect action to main.cpp. Default search text as parameter of… [\#382](https://github.com/IJHack/QtPass/pull/382) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- fix \#380 [\#381](https://github.com/IJHack/QtPass/pull/381) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Small refactoring. [\#378](https://github.com/IJHack/QtPass/pull/378) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Sorry for last error :\) [\#370](https://github.com/IJHack/QtPass/pull/370) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Optimizations :\) [\#367](https://github.com/IJHack/QtPass/pull/367) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Removed comment out \#includes [\#365](https://github.com/IJHack/QtPass/pull/365) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- fix for \#300 [\#363](https://github.com/IJHack/QtPass/pull/363) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Translated all missing content to Italian, created Release of transla… [\#361](https://github.com/IJHack/QtPass/pull/361) ([FiloSpaTeam](https://github.com/FiloSpaTeam))
- Refactoring [\#360](https://github.com/IJHack/QtPass/pull/360) ([lukedirtwalker](https://github.com/lukedirtwalker))
- Display all fields when using template setting, fixes \#273 [\#358](https://github.com/IJHack/QtPass/pull/358) ([lukedirtwalker](https://github.com/lukedirtwalker))
- Update CONTRIBUTING.md [\#354](https://github.com/IJHack/QtPass/pull/354) ([5bentz](https://github.com/5bentz))
- Add two entries in FAQ about the language [\#353](https://github.com/IJHack/QtPass/pull/353) ([5bentz](https://github.com/5bentz))
- Fix typo in french translation [\#349](https://github.com/IJHack/QtPass/pull/349) ([babolivier](https://github.com/babolivier))
- New scroll bar on large files [\#347](https://github.com/IJHack/QtPass/pull/347) ([destanyol](https://github.com/destanyol))
- Fix nested template argument list compile error [\#346](https://github.com/IJHack/QtPass/pull/346) ([martinburchell](https://github.com/martinburchell))
- Honor PREFIX during tests install [\#345](https://github.com/IJHack/QtPass/pull/345) ([SpiderX](https://github.com/SpiderX))

## [v1.2.1](https://github.com/IJHack/QtPass/tree/v1.2.1) (2018-01-04)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.2.0...v1.2.1)

**Closed issues:**

- Question: is it possible to mass import passes? [\#339](https://github.com/IJHack/QtPass/issues/339)
- Version 1.2.0 leaks passwords [\#334](https://github.com/IJHack/QtPass/issues/334)
- signed release files [\#332](https://github.com/IJHack/QtPass/issues/332)
- 2017 [\#330](https://github.com/IJHack/QtPass/issues/330)
- When importing settings from 1.1.5 or older clipboard settings revert to No Clipboard [\#232](https://github.com/IJHack/QtPass/issues/232)

**Merged pull requests:**

- Insecure password generation [\#342](https://github.com/IJHack/QtPass/pull/342) ([annejan](https://github.com/annejan))
- Add Catalan translation [\#336](https://github.com/IJHack/QtPass/pull/336) ([rbuj](https://github.com/rbuj))

## [v1.2.0](https://github.com/IJHack/QtPass/tree/v1.2.0) (2017-11-08)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.6...v1.2.0)

**Implemented enhancements:**

- Icon tray from system icon theme [\#318](https://github.com/IJHack/QtPass/issues/318)
- Copy button for each custom field [\#291](https://github.com/IJHack/QtPass/issues/291)
- Feature Request: Use primary selection instead of clipboard [\#280](https://github.com/IJHack/QtPass/issues/280)
- Add primary selection as clipboard option [\#281](https://github.com/IJHack/QtPass/pull/281) ([annejan](https://github.com/annejan))
- Feature: CTRL/CMD + Q closes the mainwindow \#258 [\#259](https://github.com/IJHack/QtPass/pull/259) ([YoshiMan](https://github.com/YoshiMan))
- Feature/testing moved sources to src added tests [\#257](https://github.com/IJHack/QtPass/pull/257) ([annejan](https://github.com/annejan))
- enabled drag and drop support for passwords and passwordfolders [\#245](https://github.com/IJHack/QtPass/pull/245) ([YoshiMan](https://github.com/YoshiMan))
- Password dialog decoupling from MW [\#242](https://github.com/IJHack/QtPass/pull/242) ([tezeb](https://github.com/tezeb))
- Refactoring of qpushbuttonwithclipboard and timers [\#241](https://github.com/IJHack/QtPass/pull/241) ([tezeb](https://github.com/tezeb))
- added a copy button for each line to paste the content into the clipboard, "pass init -- path=" command with right path-parameter, lupdate qtpass.pro [\#218](https://github.com/IJHack/QtPass/pull/218) ([YoshiMan](https://github.com/YoshiMan))

**Fixed bugs:**

- Do not hide passwords and no generator [\#267](https://github.com/IJHack/QtPass/issues/267)
- Weird behavior when turning on Git support \(auto push/pull\) with non-clean Git dir [\#128](https://github.com/IJHack/QtPass/issues/128)
- SingleApplication implementation buggy [\#26](https://github.com/IJHack/QtPass/issues/26)

**Closed issues:**

- Tab order is wrong in password dialog [\#331](https://github.com/IJHack/QtPass/issues/331)
- Missing icons since split to static lib [\#325](https://github.com/IJHack/QtPass/issues/325)
- "-session XXX" upon session restore taken as search string [\#320](https://github.com/IJHack/QtPass/issues/320)
- Instructions to install it on OSX maybe outdated [\#315](https://github.com/IJHack/QtPass/issues/315)
- QtPass hangs when trying to decrypt entry [\#313](https://github.com/IJHack/QtPass/issues/313)
- Unable to locate package \(Linux Mint 17.3\) [\#310](https://github.com/IJHack/QtPass/issues/310)
- Git commit signing [\#303](https://github.com/IJHack/QtPass/issues/303)
- Add to Linux brew [\#301](https://github.com/IJHack/QtPass/issues/301)
- Pass 1.7 testing [\#299](https://github.com/IJHack/QtPass/issues/299)
- Measure unit-test code coverage [\#298](https://github.com/IJHack/QtPass/issues/298)
- Config dialog: Propose "Password behaviour" label change [\#294](https://github.com/IJHack/QtPass/issues/294)
- make install currently broken. [\#289](https://github.com/IJHack/QtPass/issues/289)
- Unable to locate package \(Raspbian\) [\#287](https://github.com/IJHack/QtPass/issues/287)
- There is no `git cp` [\#272](https://github.com/IJHack/QtPass/issues/272)
- pass is apparently switching out pwgen [\#264](https://github.com/IJHack/QtPass/issues/264)
- Bugs since refactoring [\#262](https://github.com/IJHack/QtPass/issues/262)
- pass working fine but qtprocess failure with qtpass [\#260](https://github.com/IJHack/QtPass/issues/260)
- Feature: CTRL/CMD + Q closes the mainwindow [\#258](https://github.com/IJHack/QtPass/issues/258)
- Refactoring: removal of lastDecrypt [\#256](https://github.com/IJHack/QtPass/issues/256)
- Pass environment not set-up correctly [\#250](https://github.com/IJHack/QtPass/issues/250)
- Make fails - std c++11 not set [\#244](https://github.com/IJHack/QtPass/issues/244)
- Double-clicking might open previous entry instead of one double-clicked on [\#243](https://github.com/IJHack/QtPass/issues/243)
- Clean up ConfigDialog [\#235](https://github.com/IJHack/QtPass/issues/235)

**Merged pull requests:**

- Extract static library and separate main function [\#324](https://github.com/IJHack/QtPass/pull/324) ([tezeb](https://github.com/tezeb))
- galego actualizado [\#323](https://github.com/IJHack/QtPass/pull/323) ([xmgz](https://github.com/xmgz))
- Add SFTP, FTPS, WebDAV and WebDAVS as supported links [\#322](https://github.com/IJHack/QtPass/pull/322) ([cgonzalez](https://github.com/cgonzalez))
- Ignore cmdline arguments if -session is used. [\#321](https://github.com/IJHack/QtPass/pull/321) ([Achimh3011](https://github.com/Achimh3011))
- Finished French translation \(and proof-read the already translated strings\). [\#311](https://github.com/IJHack/QtPass/pull/311) ([Marcool04](https://github.com/Marcool04))
- Once again, code coverage [\#305](https://github.com/IJHack/QtPass/pull/305) ([tezeb](https://github.com/tezeb))
- Fixed path of resources.qrc [\#297](https://github.com/IJHack/QtPass/pull/297) ([sideeffect42](https://github.com/sideeffect42))
- Add pt_PT translation [\#295](https://github.com/IJHack/QtPass/pull/295) ([keitalbame](https://github.com/keitalbame))
- Update README.md [\#293](https://github.com/IJHack/QtPass/pull/293) ([joostruis](https://github.com/joostruis))
- small band aid fix for password generation on windows [\#276](https://github.com/IJHack/QtPass/pull/276) ([treat1](https://github.com/treat1))
- Final step in process mgmt refactoring [\#275](https://github.com/IJHack/QtPass/pull/275) ([tezeb](https://github.com/tezeb))
- Fix pwgen and refactor Pass::finished [\#271](https://github.com/IJHack/QtPass/pull/271) ([tezeb](https://github.com/tezeb))
- Process specific signals for process management [\#270](https://github.com/IJHack/QtPass/pull/270) ([tezeb](https://github.com/tezeb))
- \#239 reencrypting after a drag and drop action [\#261](https://github.com/IJHack/QtPass/pull/261) ([YoshiMan](https://github.com/YoshiMan))
- this if evaluates every time to true [\#255](https://github.com/IJHack/QtPass/pull/255) ([YoshiMan](https://github.com/YoshiMan))
- executeing pass show before editpassword dialog shows up [\#254](https://github.com/IJHack/QtPass/pull/254) ([YoshiMan](https://github.com/YoshiMan))
- Minor fix for filenames and Git push [\#251](https://github.com/IJHack/QtPass/pull/251) ([tezeb](https://github.com/tezeb))
- Process management refactoring part 2 [\#249](https://github.com/IJHack/QtPass/pull/249) ([tezeb](https://github.com/tezeb))
- refactoring - pass ifce, process mgmt [\#234](https://github.com/IJHack/QtPass/pull/234) ([tezeb](https://github.com/tezeb))
- Solve double-click issue [\#230](https://github.com/IJHack/QtPass/pull/230) ([jounathaen](https://github.com/jounathaen))
- refactoring, new QtPassSettings class, all settings should be read and written here [\#224](https://github.com/IJHack/QtPass/pull/224) ([YoshiMan](https://github.com/YoshiMan))
- Moved @YoshiMan 's copy buttons inside the line Edit [\#222](https://github.com/IJHack/QtPass/pull/222) ([jounathaen](https://github.com/jounathaen))
- UI Improvements [\#220](https://github.com/IJHack/QtPass/pull/220) ([jounathaen](https://github.com/jounathaen))
- creating password store directory, if it does not exists, de_DE translation fixes and removed obsolete translations [\#216](https://github.com/IJHack/QtPass/pull/216) ([YoshiMan](https://github.com/YoshiMan))

## [v1.1.6](https://github.com/IJHack/QtPass/tree/v1.1.6) (2016-12-02)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.5...v1.1.6)

**Implemented enhancements:**

- Feedback on copy button use [\#229](https://github.com/IJHack/QtPass/issues/229)
- Clickable URLs + open in default browser [\#226](https://github.com/IJHack/QtPass/issues/226)
- Deselecting password re-opens the file [\#221](https://github.com/IJHack/QtPass/issues/221)
- Copy password button should include tooltip to say why, when disabled [\#214](https://github.com/IJHack/QtPass/issues/214)
- QtPass starts by searching for -psn_0_12345 on macOS [\#213](https://github.com/IJHack/QtPass/issues/213)
- Copy after timeout [\#189](https://github.com/IJHack/QtPass/issues/189)
- Feature Request: Copy template fields with button [\#133](https://github.com/IJHack/QtPass/issues/133)
- Cannot create top level folder [\#127](https://github.com/IJHack/QtPass/issues/127)
- Feature: moving items \(reordering folders\) [\#116](https://github.com/IJHack/QtPass/issues/116)

**Fixed bugs:**

- Regression with new view mode when using templates and URLs [\#223](https://github.com/IJHack/QtPass/issues/223)
- Problems with high dpi screen [\#217](https://github.com/IJHack/QtPass/issues/217)
- Hangs forever on Generate GnuPG keypair [\#215](https://github.com/IJHack/QtPass/issues/215)
- recent change to passworddialog.cpp [\#188](https://github.com/IJHack/QtPass/issues/188)
- Re-opening entry in QtPass on Windows does not put login or URL values back in the right place [\#183](https://github.com/IJHack/QtPass/issues/183)

**Closed issues:**

- Click does not stick [\#233](https://github.com/IJHack/QtPass/issues/233)
- double-click on Treeview does not open the edit dialogue [\#228](https://github.com/IJHack/QtPass/issues/228)
- Windows - Enable GPG SSH Authentication [\#225](https://github.com/IJHack/QtPass/issues/225)
- We need autotype . . [\#65](https://github.com/IJHack/QtPass/issues/65)

## [v1.1.5](https://github.com/IJHack/QtPass/tree/v1.1.5) (2016-10-19)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.4...v1.1.5)

**Implemented enhancements:**

- I translated for Simplified Chinese. [\#208](https://github.com/IJHack/QtPass/issues/208)
- Short fullname hangs QtPass keypair generation process for infinite time [\#202](https://github.com/IJHack/QtPass/issues/202)
- More options for password generation [\#98](https://github.com/IJHack/QtPass/issues/98)
- Git hangs on windows [\#71](https://github.com/IJHack/QtPass/issues/71)

**Fixed bugs:**

- view box is trimming whitespace [\#210](https://github.com/IJHack/QtPass/issues/210)

**Closed issues:**

- PREFIX is now really a prefix [\#185](https://github.com/IJHack/QtPass/issues/185)
- QtPass, Git and windows [\#173](https://github.com/IJHack/QtPass/issues/173)

**Merged pull requests:**

- Allow SSH links [\#211](https://github.com/IJHack/QtPass/pull/211) ([cgonzalez](https://github.com/cgonzalez))
- Increase maximum password length to 255 [\#209](https://github.com/IJHack/QtPass/pull/209) ([vladimiroff](https://github.com/vladimiroff))
- Password templates [\#207](https://github.com/IJHack/QtPass/pull/207) ([jounathaen](https://github.com/jounathaen))
- Updated German Translation [\#206](https://github.com/IJHack/QtPass/pull/206) ([jounathaen](https://github.com/jounathaen))
- Italian translation [\#204](https://github.com/IJHack/QtPass/pull/204) ([dakk](https://github.com/dakk))
- keygendialog email and name validition \(issue 202\) [\#203](https://github.com/IJHack/QtPass/pull/203) ([dakk](https://github.com/dakk))
- Lookup validity field to check if keys are valid [\#201](https://github.com/IJHack/QtPass/pull/201) ([thotypous](https://github.com/thotypous))
- Fix spelling error [\#200](https://github.com/IJHack/QtPass/pull/200) ([innir](https://github.com/innir))

## [v1.1.4](https://github.com/IJHack/QtPass/tree/v1.1.4) (2016-09-26)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.3...v1.1.4)

**Implemented enhancements:**

- Re-assign permissions when adding users [\#161](https://github.com/IJHack/QtPass/issues/161)
- Main window immediately closes upon app launch [\#139](https://github.com/IJHack/QtPass/issues/139)

**Fixed bugs:**

- German umlauts fails [\#192](https://github.com/IJHack/QtPass/issues/192)
- Error after change configuration [\#190](https://github.com/IJHack/QtPass/issues/190)
- Bug: Special characters in Template [\#131](https://github.com/IJHack/QtPass/issues/131)
- Character encoding issue with GPG key [\#101](https://github.com/IJHack/QtPass/issues/101)
- saved password '§' turns to 'Â§' when copied to clipboard or shown when editing [\#91](https://github.com/IJHack/QtPass/issues/91)

**Closed issues:**

- Signed releases [\#186](https://github.com/IJHack/QtPass/issues/186)
- Why it's not listed in wikipedia.org/wiki/List_of_password_managers ? [\#164](https://github.com/IJHack/QtPass/issues/164)
- Bitdefender blocks installation and quarantines the .exe and .ink [\#138](https://github.com/IJHack/QtPass/issues/138)

**Merged pull requests:**

- issue 91 bugfix [\#199](https://github.com/IJHack/QtPass/pull/199) ([asalamon74](https://github.com/asalamon74))
- issue 101 bugfix [\#198](https://github.com/IJHack/QtPass/pull/198) ([asalamon74](https://github.com/asalamon74))
- Czech translation [\#195](https://github.com/IJHack/QtPass/pull/195) ([svetlemodry](https://github.com/svetlemodry))

## [v1.1.3](https://github.com/IJHack/QtPass/tree/v1.1.3) (2016-06-10)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.2...v1.1.3)

**Fixed bugs:**

- edit of password broken with active "Automatically push" [\#177](https://github.com/IJHack/QtPass/issues/177)
- Clipboard not cleared when quitting or killing application [\#171](https://github.com/IJHack/QtPass/issues/171)
- Hide content doesn't work when using templates [\#160](https://github.com/IJHack/QtPass/issues/160)

**Closed issues:**

- Add a \(small\) manpage [\#174](https://github.com/IJHack/QtPass/issues/174)

## [v1.1.2](https://github.com/IJHack/QtPass/tree/v1.1.2) (2016-06-10)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.1...v1.1.2)

**Implemented enhancements:**

- qtpass on windows, space in front of URL and Username [\#182](https://github.com/IJHack/QtPass/issues/182)

**Fixed bugs:**

- Deletion of folder doesn't work on Debian/GNU Linux [\#181](https://github.com/IJHack/QtPass/issues/181)

**Closed issues:**

- gpg: decryption failed: No secret key [\#179](https://github.com/IJHack/QtPass/issues/179)
- "gpg-agent: command get_passphrase failed: No such file or directory" [\#156](https://github.com/IJHack/QtPass/issues/156)

**Merged pull requests:**

- add Appdata file and update desktop file [\#178](https://github.com/IJHack/QtPass/pull/178) ([daveol](https://github.com/daveol))
- HTTPS everywhere [\#176](https://github.com/IJHack/QtPass/pull/176) ([da2x](https://github.com/da2x))
- Fix build issues with MSVC2015 on Windows [\#175](https://github.com/IJHack/QtPass/pull/175) ([msvi](https://github.com/msvi))

## [v1.1.1](https://github.com/IJHack/QtPass/tree/v1.1.1) (2016-04-04)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.1.0...v1.1.1)

**Implemented enhancements:**

- Signed binaries [\#149](https://github.com/IJHack/QtPass/issues/149)
- Icon theme and Cinnamon [\#146](https://github.com/IJHack/QtPass/issues/146)
- Bind a key to the clear action [\#142](https://github.com/IJHack/QtPass/issues/142)
- Installation dependencies [\#140](https://github.com/IJHack/QtPass/issues/140)
- All text input fields need example text & edit dialogue changes [\#85](https://github.com/IJHack/QtPass/issues/85)
- OSX: Qt-window closed only reappears when 'active' and using tray incon [\#77](https://github.com/IJHack/QtPass/issues/77)

**Fixed bugs:**

- Spelling bug: German translation of push and pull [\#110](https://github.com/IJHack/QtPass/issues/110)
- gpg: decryption failed: No secret key [\#92](https://github.com/IJHack/QtPass/issues/92)

**Closed issues:**

- Remove outdated Debian packaging [\#165](https://github.com/IJHack/QtPass/issues/165)
- Same name for file and folder [\#159](https://github.com/IJHack/QtPass/issues/159)
- Icons don't work on NixOS [\#157](https://github.com/IJHack/QtPass/issues/157)
- gpg: Sorry, we are in batchmode - can't get input [\#151](https://github.com/IJHack/QtPass/issues/151)

**Merged pull requests:**

- lupdate and Russian translation [\#170](https://github.com/IJHack/QtPass/pull/170) ([ahippo](https://github.com/ahippo))
- Remove path to password store in commit message and a leading space. [\#169](https://github.com/IJHack/QtPass/pull/169) ([ahippo](https://github.com/ahippo))
- Use --secure for pwgen and add more configurable options [\#168](https://github.com/IJHack/QtPass/pull/168) ([ahippo](https://github.com/ahippo))
- Remove Debian packaging [\#166](https://github.com/IJHack/QtPass/pull/166) ([innir](https://github.com/innir))
- update gl_Es [\#162](https://github.com/IJHack/QtPass/pull/162) ([xmgz](https://github.com/xmgz))
- Two UI Tweaks [\#158](https://github.com/IJHack/QtPass/pull/158) ([lftl](https://github.com/lftl))
- configwindow.ui default/start tab set to "settings" [\#154](https://github.com/IJHack/QtPass/pull/154) ([jounathaen](https://github.com/jounathaen))
- FAQ update concerning button-icons on cinnamon [\#153](https://github.com/IJHack/QtPass/pull/153) ([jounathaen](https://github.com/jounathaen))

## [v1.1.0](https://github.com/IJHack/QtPass/tree/v1.1.0) (2016-01-25)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.6...v1.1.0)

**Implemented enhancements:**

- Clear text input: use system icon instead of x [\#84](https://github.com/IJHack/QtPass/issues/84)
- System Icons on Buttons and double-click on treeView [\#124](https://github.com/IJHack/QtPass/pull/124) ([jounathaen](https://github.com/jounathaen))

**Closed issues:**

- \[resolved\] Error in compiling macOS El capitan [\#148](https://github.com/IJHack/QtPass/issues/148)

**Merged pull requests:**

- Pre 1.1 mixing [\#145](https://github.com/IJHack/QtPass/pull/145) ([annejan](https://github.com/annejan))
- RPM Spec file updates [\#137](https://github.com/IJHack/QtPass/pull/137) ([muff1nman](https://github.com/muff1nman))
- swedish translations [\#135](https://github.com/IJHack/QtPass/pull/135) ([ralphtheninja](https://github.com/ralphtheninja))

## [v1.0.6](https://github.com/IJHack/QtPass/tree/v1.0.6) (2016-01-03)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.5...v1.0.6)

**Implemented enhancements:**

- Feature: Always on top [\#118](https://github.com/IJHack/QtPass/issues/118)
- Option to show minimized instance [\#99](https://github.com/IJHack/QtPass/issues/99)

**Fixed bugs:**

- Bug: deleted record stays in memory [\#117](https://github.com/IJHack/QtPass/issues/117)

**Closed issues:**

- SIGSEGV in MainWindow::executeWrapper on clean install [\#122](https://github.com/IJHack/QtPass/issues/122)

**Merged pull requests:**

- improved the German translation [\#134](https://github.com/IJHack/QtPass/pull/134) ([retokromer](https://github.com/retokromer))
- qrand always generating the same sequence of passwords [\#129](https://github.com/IJHack/QtPass/pull/129) ([treat1](https://github.com/treat1))
- some improvements [\#126](https://github.com/IJHack/QtPass/pull/126) ([retokromer](https://github.com/retokromer))
- added one translation [\#125](https://github.com/IJHack/QtPass/pull/125) ([retokromer](https://github.com/retokromer))
- initial attempt to create a RPM spec file [\#121](https://github.com/IJHack/QtPass/pull/121) ([bram-ivs](https://github.com/bram-ivs))
- Cleanup and coding standards [\#120](https://github.com/IJHack/QtPass/pull/120) ([annejan](https://github.com/annejan))
- Modified the clipboard logic to allow for on-demand copy to clipboard. [\#119](https://github.com/IJHack/QtPass/pull/119) ([jonhanks](https://github.com/jonhanks))

## [v1.0.5](https://github.com/IJHack/QtPass/tree/v1.0.5) (2015-11-18)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.4...v1.0.5)

**Fixed bugs:**

- using pwgen adds carriage-return [\#115](https://github.com/IJHack/QtPass/issues/115)
- Enhancement: color code Git results [\#111](https://github.com/IJHack/QtPass/issues/111)

**Merged pull requests:**

- Fix bug that prints "Unknown error" to the terminal [\#113](https://github.com/IJHack/QtPass/pull/113) ([dvaerum](https://github.com/dvaerum))

## [v1.0.4](https://github.com/IJHack/QtPass/tree/v1.0.4) (2015-11-03)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.3...v1.0.4)

**Implemented enhancements:**

- Add support for RightToLeft languages [\#108](https://github.com/IJHack/QtPass/issues/108)

## [v1.0.3](https://github.com/IJHack/QtPass/tree/v1.0.3) (2015-10-25)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.2...v1.0.3)

**Implemented enhancements:**

- Get PREFIX variable from environment [\#106](https://github.com/IJHack/QtPass/issues/106)
- Password file named `git` returns error [\#105](https://github.com/IJHack/QtPass/issues/105)

**Merged pull requests:**

- Get PREFIX variable from environment [\#104](https://github.com/IJHack/QtPass/pull/104) ([jorti](https://github.com/jorti))
- spanish translations added [\#103](https://github.com/IJHack/QtPass/pull/103) ([mrpnkt](https://github.com/mrpnkt))

## [v1.0.2](https://github.com/IJHack/QtPass/tree/v1.0.2) (2015-09-24)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.1...v1.0.2)

**Closed issues:**

- Generate password: Floating point exception \(core dumped\) [\#102](https://github.com/IJHack/QtPass/issues/102)
- A way to indicate the installation prefix is needed [\#100](https://github.com/IJHack/QtPass/issues/100)
- IPv4 URLs are non-clickable [\#97](https://github.com/IJHack/QtPass/issues/97)
- app crashes when "Use pwgen" is unselected, and "Generate" is clicked. [\#95](https://github.com/IJHack/QtPass/issues/95)
- Some minor improvements on the templating part [\#93](https://github.com/IJHack/QtPass/issues/93)
- app crashes with variant of "pwgen" app [\#90](https://github.com/IJHack/QtPass/issues/90)

## [v1.0.1](https://github.com/IJHack/QtPass/tree/v1.0.1) (2015-08-09)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v1.0.0...v1.0.1)

**Implemented enhancements:**

- Users setup - key colours could be improved [\#82](https://github.com/IJHack/QtPass/issues/82)

**Closed issues:**

- When QtPass starts, focus search input box [\#89](https://github.com/IJHack/QtPass/issues/89)
- Clear the password display after some time [\#86](https://github.com/IJHack/QtPass/issues/86)
- Auto push/pull [\#83](https://github.com/IJHack/QtPass/issues/83)
- qtpass doesn't commit deletes to Git [\#81](https://github.com/IJHack/QtPass/issues/81)
- Always crashes while using the quick-search input [\#79](https://github.com/IJHack/QtPass/issues/79)
- Git initialisation [\#72](https://github.com/IJHack/QtPass/issues/72)
- Initialising new repo's doesn't work correctly [\#55](https://github.com/IJHack/QtPass/issues/55)
- gpg: Sorry, no terminal at all requested - can't get input [\#18](https://github.com/IJHack/QtPass/issues/18)

**Merged pull requests:**

- Issue 86 clear panel [\#87](https://github.com/IJHack/QtPass/pull/87) ([karlgrz](https://github.com/karlgrz))
- Update FAQ for Yubikey NEO helper in .bashrc for Ubuntu [\#80](https://github.com/IJHack/QtPass/pull/80) ([karlgrz](https://github.com/karlgrz))
- \[WIP\] Call 'pass Git init' on creation of password-store when useGit [\#78](https://github.com/IJHack/QtPass/pull/78) ([dennisdegreef](https://github.com/dennisdegreef))

## [v1.0.0](https://github.com/IJHack/QtPass/tree/v1.0.0) (2015-08-01)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.9.2...v1.0.0)

**Closed issues:**

- Yubikey Neo Pin entry not working properly on Ubuntu 15.04 [\#73](https://github.com/IJHack/QtPass/issues/73)

**Merged pull requests:**

- Updating hungarian localisation [\#76](https://github.com/IJHack/QtPass/pull/76) ([damnlie](https://github.com/damnlie))
- added DE translations [\#74](https://github.com/IJHack/QtPass/pull/74) ([Friedy](https://github.com/Friedy))

## [v0.9.2](https://github.com/IJHack/QtPass/tree/v0.9.2) (2015-07-30)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.9.1...v0.9.2)

**Closed issues:**

- Show expiration date in key setup [\#70](https://github.com/IJHack/QtPass/issues/70)

## [v0.9.1](https://github.com/IJHack/QtPass/tree/v0.9.1) (2015-07-29)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.9.0...v0.9.1)

**Closed issues:**

- Minimize on startup. [\#69](https://github.com/IJHack/QtPass/issues/69)
- tray icon in xfce [\#58](https://github.com/IJHack/QtPass/issues/58)
- Git integration [\#57](https://github.com/IJHack/QtPass/issues/57)
- Weird characters in filenames breaks loading gpg files [\#10](https://github.com/IJHack/QtPass/issues/10)

## [v0.9.0](https://github.com/IJHack/QtPass/tree/v0.9.0) (2015-07-17)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.6...v0.9.0)

**Closed issues:**

- Request: Integrate qtpass with pwgen for generating passwords. [\#68](https://github.com/IJHack/QtPass/issues/68)

## [v0.8.6](https://github.com/IJHack/QtPass/tree/v0.8.6) (2015-07-17)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.5.1...v0.8.6)

**Closed issues:**

- Copy password by Ctrl+C [\#60](https://github.com/IJHack/QtPass/issues/60)
- Remember window size and vertical pane width [\#59](https://github.com/IJHack/QtPass/issues/59)
- Multiline Editing [\#34](https://github.com/IJHack/QtPass/issues/34)

**Merged pull requests:**

- To make building successful wi Desktop Qt 5.4.0 MSVC2012 OpenGL 32bit [\#67](https://github.com/IJHack/QtPass/pull/67) ([annejan](https://github.com/annejan))

## [v0.8.5.1](https://github.com/IJHack/QtPass/tree/v0.8.5.1) (2015-07-08)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.5...v0.8.5.1)

## [v0.8.5](https://github.com/IJHack/QtPass/tree/v0.8.5) (2015-07-08)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.4...v0.8.5)

**Closed issues:**

- Won't compile on Kubuntu 15.10 [\#61](https://github.com/IJHack/QtPass/issues/61)
- Hanging process gives weird effects [\#56](https://github.com/IJHack/QtPass/issues/56)
- Directory separator actually broken by 208171fd09c55ad765fdf4fa1de9a7f0757fa72d [\#53](https://github.com/IJHack/QtPass/issues/53)

**Merged pull requests:**

- Many deadlocks and other nasty bugfixes [\#64](https://github.com/IJHack/QtPass/pull/64) ([annejan](https://github.com/annejan))
- Mention qt5-default package in readme [\#62](https://github.com/IJHack/QtPass/pull/62) ([lorrin](https://github.com/lorrin))
- Some hacks I needed for portable gpg4win release [\#54](https://github.com/IJHack/QtPass/pull/54) ([rdoeffinger](https://github.com/rdoeffinger))

## [v0.8.4](https://github.com/IJHack/QtPass/tree/v0.8.4) (2015-06-11)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.3...v0.8.4)

**Closed issues:**

- QtPass does not detect GPG installation [\#50](https://github.com/IJHack/QtPass/issues/50)
- Cannot create new folders [\#48](https://github.com/IJHack/QtPass/issues/48)
- Better error handling when no pass or gpg found initially [\#13](https://github.com/IJHack/QtPass/issues/13)

**Merged pull requests:**

- Develop [\#52](https://github.com/IJHack/QtPass/pull/52) ([annejan](https://github.com/annejan))
- Minor thingies [\#51](https://github.com/IJHack/QtPass/pull/51) ([beefcurtains](https://github.com/beefcurtains))

## [v0.8.3](https://github.com/IJHack/QtPass/tree/v0.8.3) (2015-06-09)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.2...v0.8.3)

**Merged pull requests:**

- Bugfixes [\#49](https://github.com/IJHack/QtPass/pull/49) ([rdoeffinger](https://github.com/rdoeffinger))

## [v0.8.2](https://github.com/IJHack/QtPass/tree/v0.8.2) (2015-05-27)

[Full Changelog](https://github.com/IJHack/QtPass/compare/v0.8.1...v0.8.2)

**Closed issues:**

- Typo in 37f17f3808c1c97bd72c165a530c67a4bfb82edb? [\#45](https://github.com/IJHack/QtPass/issues/45)
- Signing of keys from user management [\#41](https://github.com/IJHack/QtPass/issues/41)

**Merged pull requests:**

- Provide more information in user list. [\#47](https://github.com/IJHack/QtPass/pull/47) ([rdoeffinger](https://github.com/rdoeffinger))
- Enable C++11 and use it to simplify loops. [\#46](https://github.com/IJHack/QtPass/pull/46) ([rdoeffinger](https://github.com/rdoeffinger))

## [v0.8.1](https://github.com/IJHack/QtPass/tree/v0.8.1) (2015-05-06)

[Full Changelog](https://github.com/IJHack/QtPass/compare/c2eb3dff58e4de577f6c250ad225d42f762b6c26...v0.8.1)

**Fixed bugs:**

- Some items not found on first search [\#8](https://github.com/IJHack/QtPass/issues/8)

**Closed issues:**

- compiling qtpass on Ubuntu 15.04 - fails due to newer qmake version [\#43](https://github.com/IJHack/QtPass/issues/43)
- QProcess::start: Process is already running [\#40](https://github.com/IJHack/QtPass/issues/40)
- Extra line breaks seem to be added to the \(HTML\) output [\#39](https://github.com/IJHack/QtPass/issues/39)
- Missing develop branch and release testing [\#38](https://github.com/IJHack/QtPass/issues/38)
- Windows WebDAV broken by 24f8dec3c203921f765e923e6ae6a4069b8cf50a [\#36](https://github.com/IJHack/QtPass/issues/36)
- .gpg-id file not added to Git [\#35](https://github.com/IJHack/QtPass/issues/35)
- Icon filenames [\#31](https://github.com/IJHack/QtPass/issues/31)
- `GNUPGHOME` environment variable [\#30](https://github.com/IJHack/QtPass/issues/30)
- Feature: webdav alternative to Git [\#28](https://github.com/IJHack/QtPass/issues/28)
- Windows: not working due to pointless use of "sh" [\#16](https://github.com/IJHack/QtPass/issues/16)
- Windows: support static build and enable ASLR and NX [\#15](https://github.com/IJHack/QtPass/issues/15)
- Some paths to executables are printed when starting up [\#11](https://github.com/IJHack/QtPass/issues/11)

**Merged pull requests:**

- SingleApplication per user and leading newline removed from output [\#44](https://github.com/IJHack/QtPass/pull/44) ([annejan](https://github.com/annejan))
- User filtering and many fixes [\#42](https://github.com/IJHack/QtPass/pull/42) ([annejan](https://github.com/annejan))
- Re-enable Windows WebDAV support. [\#37](https://github.com/IJHack/QtPass/pull/37) ([rdoeffinger](https://github.com/rdoeffinger))
- User robustness [\#33](https://github.com/IJHack/QtPass/pull/33) ([rdoeffinger](https://github.com/rdoeffinger))
- Add WebDAV support. [\#29](https://github.com/IJHack/QtPass/pull/29) ([rdoeffinger](https://github.com/rdoeffinger))
- Add nosingleapp config. [\#27](https://github.com/IJHack/QtPass/pull/27) ([rdoeffinger](https://github.com/rdoeffinger))
- Add Makefile with commands to make a binary release ZIP file. [\#25](https://github.com/IJHack/QtPass/pull/25) ([rdoeffinger](https://github.com/rdoeffinger))
- Start process only after we finished disabling UI elements etc. [\#24](https://github.com/IJHack/QtPass/pull/24) ([rdoeffinger](https://github.com/rdoeffinger))
- Support for editing .gpg-id via GUI with public keyring list. [\#23](https://github.com/IJHack/QtPass/pull/23) ([rdoeffinger](https://github.com/rdoeffinger))
- More proper support for subdirectories. [\#22](https://github.com/IJHack/QtPass/pull/22) ([rdoeffinger](https://github.com/rdoeffinger))
- Russian translation \(+typo fixed\) [\#20](https://github.com/IJHack/QtPass/pull/20) ([mexus](https://github.com/mexus))
- Windows-related fixes. [\#17](https://github.com/IJHack/QtPass/pull/17) ([rdoeffinger](https://github.com/rdoeffinger))
- Deal with "special" characters [\#14](https://github.com/IJHack/QtPass/pull/14) ([JiCiT](https://github.com/JiCiT))
- galician and spanish localization files created [\#12](https://github.com/IJHack/QtPass/pull/12) ([xmgz](https://github.com/xmgz))
- Update localization_hu_HU.ts [\#9](https://github.com/IJHack/QtPass/pull/9) ([damnlie](https://github.com/damnlie))
- Replace which invocations with actual path resolution code [\#7](https://github.com/IJHack/QtPass/pull/7) ([shitbangs](https://github.com/shitbangs))
- Added Swedish and Polish localization to resources [\#6](https://github.com/IJHack/QtPass/pull/6) ([iamtew](https://github.com/iamtew))
- Swedish localization [\#5](https://github.com/IJHack/QtPass/pull/5) ([iamtew](https://github.com/iamtew))
- Update localization_hu_HU.ts [\#4](https://github.com/IJHack/QtPass/pull/4) ([reesenemesis](https://github.com/reesenemesis))
- Update localization_hu_HU.ts [\#3](https://github.com/IJHack/QtPass/pull/3) ([reesenemesis](https://github.com/reesenemesis))
- [pass](http://www.passwordstore.org/) [\#2](https://github.com/IJHack/QtPass/pull/2) ([guaka](https://github.com/guaka))
- Beginning of German translation [\#1](https://github.com/IJHack/QtPass/pull/1) ([mwfc](https://github.com/mwfc))
