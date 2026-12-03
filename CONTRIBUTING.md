# Contributing

Make sure you have read the [FAQ](FAQ.md)

Thank you for wanting to contribute to making QtPass awesome.

Everyone taking part in QtPass, in issues, pull requests, Weblate or anywhere
else, is expected to follow the [Code of Conduct](CODE_OF_CONDUCT.md). Report
problems to <help@qtpass.org>.

## Getting Started

- **Build it:** see [README.md's "From Source" section](README.md#from-source)
  for dependencies and the one-line `qmake6 && make` build. [Windows.md](Windows.md)
  covers Windows specifically.
- **Find your way around:** the [developer documentation](https://qtpass.org/docs/)
  starts with an overview of the two backends (`RealPass`/`ImitatePass`), how
  an operation flows through the code and where to begin reading, and
  documents every class down to its private members.
  [CLAUDE.md's Architecture section](CLAUDE.md#architecture) is a shorter map
  of the same ground, written for AI agents working on this repository.
- **Find something to work on:** issues labelled
  [`good first issue`](https://github.com/IJHack/QtPass/labels/good%20first%20issue)
  or [`help wanted`](https://github.com/IJHack/QtPass/labels/help%20wanted) are
  a good place to start. Not sure where to begin, or have a question before
  opening an issue? Ask in
  [Discussions](https://github.com/IJHack/QtPass/discussions) or email
  <help@qtpass.org>.
- **Run the tests:** `make check` builds and runs the Qt Test suite in
  `tests/auto/`; see step 2 below for what a pull request is expected to add.

## Pull Request Process

1. **Sign your commits** - All commits must be signed (with GPG or SSH) and signed off under the
   [Developer Certificate of Origin](https://developercertificate.org):
   `git commit -s -S -m "description"` (`-S` signs, `-s` adds the `Signed-off-by:` line).
   Translation updates from [Weblate](https://hosted.weblate.org/projects/qtpass/) arrive as
   Weblate's own commits without a sign-off; a committer reviews them before merging.
2. **Add tests** - New features and bugfixes come with tests in `tests/auto/`, and `make check`
   must pass. Format the C++ files you changed with `clang-format --style=file -i <file>...`;
   CI runs the linters on Pull Requests that change code, build files, scripts or documentation.
3. Ensure install or build dependencies and artifacts are not committed.
4. When adding big new features or changes to the build tool, update the [README.md](README.md) to reflect those.
5. Make sure you update all the CI configs if needed. These run on every Pull Request.
6. Increase the version numbers in relevant files when applicable.
   The versioning scheme we use is [PrideVer](https://pridever.org/).
7. A Pull Request is merged once CI and the automated review pass and a committer other than its
   last pusher has approved it; committers then merge their own. A Pull Request from outside the
   team is reviewed by a committer, who merges it.

## Coding standards

- **Format:** C++ follows [`.clang-format`](.clang-format); format the
  files you change with `clang-format --style=file -i <file>...`.
- **Static analysis:** [`.clang-tidy`](.clang-tidy) lists the clang-tidy
  checks, and the Static analysis workflow runs clang-tidy and clazy on
  `src/` with warnings as errors. CodeQL runs on every pull request to
  `main` or `1.8`.
- **Compiler warnings:** with GCC and Clang the build uses `-Wall -Wextra`
  (qmake's default `warn_on`, as the generated Makefiles show); a pull
  request adds no new warnings.
- **Documentation:** every class, function and member in `src/` has a
  Doxygen comment; the Documentation workflow fails on a missing one.
  Helpers in an anonymous namespace are not checked (the `Doxyfile` does
  not extract them), but get a comment all the same.
- **Tests:** see step 2 of the Pull Request Process above.

The project's [governance](GOVERNANCE.md) says who reviews and merges.

## AI assistance

Using an AI coding assistant is fine. The rules:

- **Disclose it.** Add a `Co-Authored-By:` trailer naming the tool or model to each assisted commit (for example `Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>`), or say so in the pull request description.
- **You are the author.** Read, understand and test everything you submit; do not open a pull request with output you cannot explain. The DCO sign-off applies to assisted commits exactly as to hand-written ones.
- **Keep secrets out.** Never paste password-store contents, GPG key material or other private data into an assistant.
- **AI review findings are advisory.** CodeRabbit and Copilot comment on pull requests; verify each finding against the code, fix what is real, and answer false positives with a short explanation instead of a change.
- **Machine-drafted translations stay `type="unfinished"`** in the `.ts` files so native speakers can finalise them on Weblate.

Agents working on this repository should read [AGENTS.md](AGENTS.md) and the skills under `.opencode/skills/`.

## Translations

QtPass uses [Weblate](https://hosted.weblate.org/projects/qtpass/qtpass/) for translations. The old Transifex project is no longer synced: translate on Weblate.

To add a new language:

- Add your language code to `src/src.pro` under TRANSLATIONS
- If you have an existing build, run `make distclean` first (prevents stale generated files like `ui_*.h` from being included)
- Determine which qmake command your Qt 6 installation provides: run `qmake6 -v` (or `qmake -v` if `qmake6` is unavailable) and confirm it shows Qt version 6.8 or newer.
- Run that same command (`qmake6` or `qmake`) **at the repository root**, then `make lupdate`; the target runs `lupdate` over both `src/` and `main/` and updates every `.ts` file. Do not run `lupdate` on `src/src.pro` alone: that misses the strings in `main/`. A plain `qmake6` run leaves `localization/` untouched.
- Edit the `.ts` file with Qt Linguist: `linguist localization/localization_<lang>.ts`

Qt Linguist has helpful [in-context translation options](https://doc.qt.io/qt-6/linguist-translators.html).

## Windows Developers: Symlink Setup

This repository contains a symlink (`.claude` -> `.opencode`). Windows developers need to enable symlink support:

**Option 1:** Enable Developer Mode on Windows 10+ (recommended)

- Go to Settings > Update & Security > For developers
- Enable "Developer Mode"

**Option 2:** Configure Git to use symlinks

```bash
git config core.symlinks true
```

Set this before cloning the repository.

**Warning:** Without symlink support enabled, `.claude` will be checked out as a regular text file containing the path ".opencode" instead of a proper symlink.

**Troubleshooting:** After cloning:

- Run `ls -l .claude` (Git Bash) or `dir .claude` (CMD) to verify it shows as a symlink, not a regular file.
- If it appears as a regular file, set `core.symlinks=true` in your Git config, then re-checkout the file or re-clone the repository to restore the proper symlink.

## Getting Help

- Open an [issue](https://github.com/IJHack/QtPass/issues) for bugs or feature requests
- Ask in [Discussions](https://github.com/IJHack/QtPass/discussions) for questions that
  are not a bug or feature request
- Email [help@qtpass.org](mailto:help@qtpass.org) for general questions

## License

QtPass is released under the GNU GPL v3.0 license.
<https://www.gnu.org/licenses/gpl-3.0.html>
