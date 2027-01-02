# Changelog

## [Unreleased] — 1.8.7

### Security

- **A drop at the edge of a folder's row is refused.** In the store tree,
  an entry let go on the upper or lower edge of a folder's row (about a
  third of its height) went to the folder one level up, not into the folder
  under the pointer. With the `pass` backend it was then re-encrypted for
  that folder's readers (`pass mv` does that), and pushed with automatic
  push on, without a question; with the native backend a moved entry stays
  as it was encrypted, so it only landed in the wrong folder. A drop on the
  line between a folder's row and the row next to it now does nothing: let
  go on the folder's name to move an entry into it. The upper edge of the
  first row below a folder, also below an open folder's contents, is such a
  line too. A drop between two entries of one folder still goes to that
  folder.
- **Three more questions show names as they are written.** "Force
  overwrite?" after a drop, "Delete password?" / "Delete folder?" and
  "Re-encrypt passwords" name an entry or a folder. A name with markup in it
  (`<b>`, `<br>`, a table) was laid out as such, so the question could show
  another name than the one it was about. Names come from the store, which
  others can write. They are now shown character for character, with a
  line break or a direction-changing character in a name as a replacement
  character.
- **No to "Force overwrite?" moves nothing.** An entry dropped on another
  entry asks before it replaces that one. After a No, the drop was still
  handed to the backend as "not forced", which looked at the store again:
  if the entry dropped on had become a folder meanwhile (a pull, a sync
  tool), the dragged entry was moved or copied into it. With the `pass`
  backend, and for a copy with the native one, it was then re-encrypted for
  that folder's readers. A No now ends the drop.
- **"Rename" takes a name, never a folder to move into.** A rename to the
  name of a folder that was already there moved the entry or the folder
  into that folder: both backends take such a name for "put it in there".
  The same went for an entry renamed to `x` beside a folder named `x.gpg`,
  for a folder dragged onto a folder that already held a folder of its
  name, and for an entry dragged onto a folder that held a folder named
  like the entry's file. With the `pass` backend what was moved was then
  re-encrypted for that folder's readers, without a question about the
  entry itself; so was an entry dropped, with Yes to replacing it, on an
  entry that has a folder of its name beside it. All of these are now
  refused with "A folder named ... already exists", and nothing is moved.
  OK on the name the item already has does nothing, and neither does a
  folder dropped on the folder it is in.

  What you lose: typing the name of an existing folder in "Rename" no
  longer moves the item into that folder. Drag it there, or type
  `folder/name`. An entry gets the name of a folder beside it only when you
  type that name with `.gpg`, and only with the native backend. With `pass`
  a drop cannot replace an entry that has a folder of its name beside it.
  QtPass checks when you confirm: a folder that appears after that (a pull,
  another program) is still entered.

- **A click on a folder's arrow no longer deselects the folder.** Opening or
  closing the selected folder with the arrow in front of its name counted as
  a second click on it, and the folder was deselected. Users from the toolbar
  was then for the whole store: ticking someone there gave them every entry,
  not the one folder. Nobody else has to do anything for this. The highlight
  did go away, and the dialog now says which folder it is for. Now the arrow
  opens or closes the folder and leaves the selection as it is. A click on
  the name of the selected folder still deselects it.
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
  of at most 1 MiB, without following a link, and does not write where `info`
  or the file is a link. Where one of them is a link, or `info/attributes` or
  `commondir` is no regular file of that size, QtPass leaves it alone and
  does not pin. Not closed yet: a `.git` file or a `commondir` can still name
  another repository, which then gets the lines.
- **Users is for the folder the tree shows as chosen, and says which.**
  **Users** opened for the folder of the last click, not for the folder
  selected now. After a click on one folder, selecting another with the arrow
  keys, or opening the right-click menu on another, still opened the list of
  the first. Nothing in the dialog told: for a folder that uses the store's
  list it shows the same keys as for the store. Removing someone there wrote a
  list for that one folder and left them on the list you meant, so they kept
  reading its other entries and everything saved later; adding someone gave
  them a folder you did not mean. A row that was only current, a row inside a
  folder collapsed again, and a row in the tree while content search results
  cover it counted as chosen too. Users now reads the tree each time: the row
  that shows as selected, or the whole store when there is none. The first
  line of the dialog names the folder, or says "For the whole password
  store".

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

### Bugfixes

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

### Upgrade Notes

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
  unchanged, and its checks before a pass run probe the lines as pass will. A line that is a name, or a name with
  an address (`Bob <bob@example.com>`), is still handed to gpg as written
  and matches every key whose user ID contains it: name recipients by
  fingerprint (scan finding ANT-2026-989BJN2S).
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

### Changed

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

### New Features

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

### Tests

- Test suites grew from 11 to 25: widget tests for MainWindow, ConfigDialog,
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
