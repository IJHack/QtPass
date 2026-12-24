# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## About QtPass

QtPass is a multi-platform GUI for [pass](https://www.passwordstore.org/), the standard Unix password manager. It supports Linux, BSD, macOS, and Windows, using either the `pass` command-line tool or direct `gpg2`/`Git` integration.

## Build

```bash
# Full build
qmake6 && make -j4

# With tests
make check

# With coverage
qmake6 -r CONFIG+=coverage
make -j4
make lcov
```

Qt 6.8 or newer is required — the floor is what CI builds, so nothing older can regress unnoticed (CI tests Qt 6.8, 6.11 and 6.12; Qt 5 support ended with QtPass 1.8). The project uses qmake with a subdirs layout: `src/` (library), `main/` (executable), `tests/` (unit tests), shared config in `qtpass.pri`.

## Testing

Qt Test framework. Tests live in `tests/auto/` subdirectories: util, ui, model, settings, passwordconfig, filecontent, simpletransaction, gpgkeystate (all platforms); executor and integration are excluded on Windows per `tests/auto/auto.pro`.

```bash
# Run all tests
make check

# Run a specific test binary
./tests/auto/util/tst_util

# Run a single test function
./tests/auto/util/tst_util testFunctionName

# Verbose output
./tests/auto/util/tst_util -v2
```

Fuzz targets (libFuzzer, clang) for the untrusted-input parsers live in `tests/fuzz/`; `tests/fuzz/build.sh OUTDIR` builds them against an instrumented `src/` library, then run e.g. `OUTDIR/fuzz_totp -max_total_time=60 tests/fuzz/corpus/fuzz_totp`. The Fuzz workflow runs them on changes and weekly.

## Linting

```bash
# C++ formatting
clang-format --style=file -i <source-file>

# Markdown/YAML formatting
npx prettier --write "**/*.md" "**/*.yml"
npx prettier --check "**/*.md" "**/*.yml"

# Local CI check
act push -W .github/workflows/lint.yml -j build
```

## Architecture

**Two-mode design:** QtPass operates in two modes controlled by `QtPassSettings`:

- **RealPass** (`src/realpass.h`): delegates all operations to the `pass` command-line tool
- **ImitatePass** (`src/imitatepass.h`): directly invokes `gpg2`/`git` when `pass` is unavailable

Both inherit from `Pass` (`src/pass.h`), an abstract base exposing the password store API via Qt signals/slots.

**Core classes:**

- `MainWindow` — central UI orchestrator; owns the `Pass` instance and `StoreModel`
- `Pass` / `RealPass` / `ImitatePass` — password store operations (add, edit, delete, copy, show, Git); `PassBackendFactory` (`src/passbackendfactory.h`) owns backend selection/lifecycle
- `Executor` (`src/executor.h`) — FIFO queue for external process execution; all `gpg`/`git`/`pass` calls go through here
- `StoreModel` (`src/storemodel.h`) — `QSortFilterProxyModel` wrapping `QFileSystemModel` for the password tree; `rootIndexFor()` maps a directory to the tree root
- `StoreTree` (`src/storetree.h`) — owns the `QFileSystemModel` + `StoreModel` behind the tree view; `setStore()` re-roots all three at once, `dirFor()/fileFor()` (and the `current*` variants) are the two index→path mappings; `Util::getDir` lived here before
- `ProcessOutputPanel` (`src/processoutputpanel.h`) — the dockable "Process Output" console (numbering, trimming, 1000-line cap, sticky auto-scroll, process-name/sensitivity mapping); MainWindow only feeds and shows it
- `ClipboardManager` (`src/clipboardmanager.h`) — puts secrets on the clipboard, tracks what it copied, autoclear timer; owned by `QtPass`, emits `statusMessage` instead of touching the UI
- `Profile` / `Profiles` (`src/profile.h`) — one named store (path, signing key, tri-state Git flags as `std::optional<bool>`) and the name→Profile map `QtPassSettings::getProfiles()/setProfiles()` trade in; on-disk keys unchanged
- `QtPassSettings` (`src/qtpasssettings.h`) — singleton managing all app configuration via `QSettings`; `AppSettings` (`src/appsettings.h`) + `SettingsSerializer` (`src/settingsserializer.h`) are the value-object/load-save facade
- `FileContent` (`src/filecontent.h`) — parses password files; supports template fields beyond the first line
- `Util` (`src/util.h`) — static path/binary-discovery helpers, now narrowed (no model or widget includes any more): `PathValidator` (store-boundary checks), `SshAuthSock` (SSH_AUTH_SOCK discovery), and `TemplateIO` (`.templates`/`.default_template` I/O) are split out
- `MainWindow` helpers: `GrepSearchController` (`src/grepsearchcontroller.h`) owns content-search state; `PasswordDisplayPanel` (`src/passworddisplaypanel.h`) renders decrypted fields into the grid

**Signal/slot flow:** `MainWindow` calls `Pass` methods → `Pass` queues commands via `Executor` → `Executor` emits signals with stdout/stderr → `Pass` processes output and emits higher-level signals → `MainWindow` updates the UI.

## Git Workflow

```bash
git checkout -b fix/description
git commit -S -m "description"          # always sign commits
git push -u origin fix/description
gh pr create --title "..." --body "## Summary\n- ..."
# Before merge: rebase onto main
git pull --rebase origin main
```

When CodeRabbit/AI flags a PR issue: verify it, fix if real, push, comment with resolution. If false positive, explain and mark resolved.

## Key Conventions

- Use `QCoreApplication::arguments()` instead of raw `argv[]` for CLI argument parsing
- Wrap all user-facing strings with `tr()`
- Use `QDir::cleanPath()` for cross-platform path normalization
- Use `std::as_const()`; this repository enforces C++17, so `qAsConst()` is a legacy pre-C++17 fallback and must not be introduced
- Store indices (not pointers) in `Qt::UserRole` data on model items
- Use `QPalette` colors instead of hardcoded values for theme-aware UI
- Check for null from `screenAt()` before dereferencing
- C++17 standard; SPDX license headers (`GPL-3.0-or-later`)

## Doxygen

CI enforces zero Doxygen warnings (`WARN_AS_ERROR = FAIL_ON_WARNINGS` in `Doxyfile`). The docs are for contributors, not an API reference: `EXTRACT_PRIVATE` is on and `.cpp` files are parsed.

- Every symbol must have a `/** @brief ... */` doc block with `@param`/`@return` where applicable: private members, slots, member variables and enum values included.
- Each file starts with a `@file` block, and each class carries an `@ingroup` for one of the topics in `doxygen/groups.dox`.
- The header block is the contract. For a function declared in a header, a block on the definition in the `.cpp` is plain prose about the implementation, without `@brief`/`@param`/`@return` (repeating them is a warning).
- A function that exists only in a `.cpp` file, such as a `static` helper, has no header block, so its full `@brief`/`@param`/`@return` block goes on the definition.
- The landing page is `doxygen/mainpage.md`.

```bash
# Check locally: progress goes to stdout, warnings to stderr, and any
# warning fails CI (WARN_AS_ERROR = FAIL_ON_WARNINGS)
doxygen Doxyfile >/dev/null
```

Common pitfalls: unnamed parameters in declarations, orphaned doc blocks not immediately above their declaration, missing `@return` on non-void functions, `@param` repeated on the `.cpp` definition, "QtPass" in prose auto-linking to the `QtPass` class (write `%QtPass` for the application).

## Localization

Translation files are `.ts` files in `localization/`. Translations are normally managed via [Weblate](https://hosted.weblate.org/projects/qtpass/qtpass/), but direct `.ts` edits are appropriate for:

- Fixing reviewer-flagged bugs (placeholder mismatches like `% 1` vs `%1`, broken HTML tags, made-up words from MT, mixed-script artifacts).
- Batch corrections suggested by native-speaker reviewers on a PR.
- Filling empty entries with best-effort translations marked `type="unfinished"` for Weblate to refine.

After changing **source** strings (English in code), run `qmake6 && make lupdate` at the repository root to refresh translation source references (a plain `qmake6` no longer touches `localization/`); that step is purely mechanical and affects every locale file.

## Skills

Specialized skills are available for common workflows:

- `qtpass-fixing` — bugfix patterns
- `qtpass-testing` — Qt Test structure and patterns
- `qtpass-linting` — CI/CD and formatters
- `qtpass-localization` — translation workflow
- `qtpass-localization-audit` — structural audit of `.ts` files (placeholders, HTML balance, mnemonics, mixed-script)
- `qtpass-github` — PRs, issues, merging
- `qtpass-releasing` — release process
- `qtpass-docs` — documentation guide
