# Assurance case

Why we believe QtPass meets its security requirements. The details live in
[SECURITY.md](SECURITY.md); this page ties them together: what QtPass has to
protect, where it trusts what, how the design follows secure design
principles, which common weaknesses it counters, and how that is checked.

## What QtPass protects

QtPass is a graphical frontend for [pass](https://www.passwordstore.org/).
It does not implement encryption itself: entries are encrypted with GnuPG to
the keys listed in each folder's `.gpg-id`. What QtPass is responsible for:

- **The secrets it shows.** A decrypted entry exists in QtPass's memory, on
  the screen and, when asked, on the clipboard.
- **Whom the entries are encrypted to.** QtPass writes and reads the
  recipient lists (`.gpg-id`) and re-encrypts entries to them. A wrong list
  hands entries to the wrong people.
- **The store's files.** QtPass adds, edits, moves, copies and deletes files
  in the store, and runs Git there.

It does not protect against an attacker who controls the user's account or
machine: such an attacker can read what QtPass shows and what `gpg-agent`
holds.

## Trust boundaries

- **The user and their configuration** are trusted: the settings, the
  configured store root (also when it is a link) and the configured `gpg`,
  `git` and `pass` programs.
- **GnuPG** is trusted to encrypt, decrypt and sign. With GnuPG, QtPass never
  holds a secret key; `gpg-agent` and pinentry do.
- **The contents of the store are not trusted.** A store is often shared (a
  team's Git repository, a synced folder), so a co-writer can put anything in
  it: links, other people's recipient lists, a `.git` with hooks, files that
  are no regular files. SECURITY.md lists how QtPass treats each of these.
- **Output of other programs** (`gpg`'s listings, Git's status) is parsed as
  data: machine-readable formats (`--with-colons`, `--status-fd`) where gpg
  offers them, with limits on how much is read.
- **Text from the store that reaches the screen** (entry names, user IDs,
  field values) is shown with control characters and bidirectional overrides
  replaced, so it cannot disguise itself.

## Secure design principles

How QtPass applies the principles of Saltzer and Schroeder:

- **Economy of mechanism:** cryptography is left to GnuPG; QtPass adds no
  cipher, key handling or network code of its own.
- **Fail-safe defaults:** a recipient list that does not verify, a key ID
  that more than one key holds, or a list QtPass cannot read leads to
  nothing being encrypted, not to a fallback. A link inside the store is
  neither an entry nor a folder.
- **Complete mediation:** with the native backend, a signed `.gpg-id` is
  verified over the exact bytes QtPass then encrypts to (with the `pass`
  backend, `pass` reads the list again and checks only the signature);
  files are read through the handle that was checked (`O_NOFOLLOW`, then
  `fstat` on that descriptor), not by name again.
- **Least privilege:** QtPass runs as the user and needs no other rights.
  With the native backend, `gpg` never opens a path in the store for
  output; QtPass places the result itself. The `pass` backend runs
  `pass insert`, which writes the entry's path directly.
- **Separation of privilege:** changing whom a signed store encrypts to needs
  both write access to the store and the signing key.
- **Psychological acceptability:** before re-encryption would give an entry
  to someone who cannot read it now, QtPass asks, and names the entries.
  The limits are in SECURITY.md: who can read an entry is judged by the
  recipient IDs it carries, which a writer can forge, and with the `pass`
  backend QtPass asks once for the whole run.

## Common weaknesses countered

- **Command injection (CWE-78):** `gpg`, `git` and `pass` are started with
  an argument list, never through a shell; passwords and passphrases go on
  standard input and are not logged.
- **Path traversal and link following (CWE-22, CWE-59):** store paths are
  checked for `..`, absolute paths, symbolic links and junctions; reads below
  the store go folder by folder without following links (`openat` with
  `O_NOFOLLOW`; on Windows each folder is held open).
- **Race conditions between check and use (CWE-367):** files are checked and
  read through one open handle; with the native backend, entries and
  recipient lists are written to a temporary file next to the target,
  renamed into place, and compared by device and inode afterwards.
- **Memory safety (CWE-119, CWE-416):** the test suite runs under
  AddressSanitizer and UndefinedBehaviorSanitizer in CI, and the parsers for
  entries, `.gpg-id` files, gpg's colon output and TOTP data are fuzzed.
- **Resource exhaustion (CWE-400):** files are read only up to a size limit,
  the output of other programs is capped, and a command that does not finish
  can be stopped.
- **Untrusted search path (CWE-426, CWE-427):** Git is kept from
  repositories above the store and, on Unix, from a `.git` that neither the
  user owns nor `safe.directory` trusts. This does not make Git hooks safe:
  Git runs the hooks of a `.git` the user owns with the user's rights, so a
  store's `.git` received from elsewhere is to be treated as a script, as
  SECURITY.md warns.
- **Deceptive text (CWE-451):** control characters and bidirectional
  overrides in displayed text are replaced.

## How this is checked

- **Tests:** the Qt Test suites in `tests/auto/` run on Linux, macOS and
  Windows for every pull request to `main` or `1.8` that changes code,
  including tests for the refusals listed in SECURITY.md.
- **Sanitizers:** one CI job builds and tests with ASan and UBSan; a finding
  fails it.
- **Fuzzing:** `tests/fuzz/` has libFuzzer targets for the parsers above,
  built by the Fuzz workflow.
- **Static analysis:** clang-tidy and clazy with warnings as errors, CodeQL
  on every pull request to `main` and `1.8`, and a weekly Coverity Scan.
- **Review:** every change reaches `main` through a reviewed pull request
  (see [GOVERNANCE.md](GOVERNANCE.md)).
- **Reports:** vulnerabilities are handled as described in
  [SECURITY.md](SECURITY.md#reporting-a-vulnerability).
