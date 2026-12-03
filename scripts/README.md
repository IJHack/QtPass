# QtPass Scripts

This directory contains helper scripts for development and releases.

## Development

| Script                         | Description                                              |
| ------------------------------ | -------------------------------------------------------- |
| `generate-compile-commands.sh` | Generate `compile_commands.json` for IDE/LSP tooling     |
| `build-windows.cmd`            | Set up the MSVC x64 + Qt environment and build (Windows) |

## Release

| Script                   | Description                                      |
| ------------------------ | ------------------------------------------------ |
| `build-appimage.sh`      | Build a relocatable Linux AppImage               |
| `release-linux.sh`       | Build and install on Linux                       |
| `release-mac.sh`         | Build, package and optionally notarize for macOS |
| `sign-release-assets.sh` | Sign release artifacts with GPG                  |

## Maintenance

| Script          | Description                                        |
| --------------- | -------------------------------------------------- |
| `deps_watch.py` | Report new Qt, GnuPG and Git releases and new CVEs |

## Usage

### Generate compile_commands.json

For IDE/LSP code completion:

```bash
./scripts/generate-compile-commands.sh
```

### Build on Windows

From any `cmd.exe`; loads the Visual Studio x64 environment and picks an MSVC Qt:

```cmd
scripts\build-windows.cmd
scripts\build-windows.cmd check
```

Set `QT_DIR` to select a specific Qt. See [Windows.md](../Windows.md).

### Build an AppImage

Produces `dist/QtPass-<version>-x86_64.AppImage` from the working tree:

```bash
./scripts/build-appimage.sh [output-directory]
```

Needs Qt 6.8+ (`qmake6`) and network access to fetch `linuxdeploy` and its Qt
plugin. Set `VERSION` to override the version taken from `qtpass.pri`.

Only Qt and the C++ runtime are bundled: unlike the Flatpak, an AppImage is
not sandboxed, so QtPass keeps resolving `pass`, `gpg2` and `git` from the
host's `$PATH` and talks to the host `gpg-agent` directly.

### Watch dependencies

```bash
python3 scripts/deps_watch.py [--state FILE] [--force] [--dry-run]
```

Prints a `NEW release` or `NEW cve` line for each release of Qt (the newest
6.x and the 6.8 line), GnuPG and its libraries or Git, and each CVE naming
them or `pass`, that is new since the last run. The first run records a
baseline; a run within 23 hours of the last one does nothing. State is kept
in `$XDG_STATE_HOME/qtpass/deps-watch.json` unless `--state` says otherwise.
The daily job that runs it opens an issue, labelled `dependencies`, for each
line (see [SECURITY.md](../SECURITY.md)). Tests:
`python3 scripts/test_deps_watch.py`.

### Release Scripts

See the [qtpass-releasing skill](../.opencode/skills/qtpass-releasing/SKILL.md) for detailed release workflow.
