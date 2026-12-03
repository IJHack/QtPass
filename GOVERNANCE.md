# Governance

QtPass is a project of [IJHack](https://github.com/IJHack). This page says
who decides what, and how.

## Roles

- **Maintainer:** [Anne Jan Brouwer](https://github.com/annejan). Sets the
  direction of the project, decides when people disagree, cuts the
  releases and approves every code-signing request. Security reports go to
  the maintainer (see [SECURITY.md](SECURITY.md)).
- **Committers:** the IJHack members with write access to this repository.
  They review and merge pull requests and triage issues. Releases are
  tagged and signed by the maintainer (see the table below).
- **Contributors:** everyone who opens an issue, sends a pull request,
  translates on [Weblate](https://hosted.weblate.org/projects/qtpass/) or
  helps others. No membership is needed.

The current committers are the members of the
[IJHack organization](https://github.com/IJHack) with write access to
QtPass. The IJHack organization requires two-factor authentication for
every member, with an authenticator app or a passkey; SMS is not accepted.

## Who has access to what

| Resource                                                                        | Who                                                                                         |
| ------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| Merging to `main` and `1.8`, repository settings                                | [Anne Jan Brouwer](https://github.com/annejan), [burne-code](https://github.com/burne-code) |
| Release signing key (GPG) and release tags                                      | Anne Jan Brouwer                                                                            |
| Approving Windows code-signing requests (SignPath)                              | Anne Jan Brouwer                                                                            |
| Security reports (<help@qtpass.org>, private advisories)                        | Anne Jan Brouwer, burne-code                                                                |
| The `qtpass.org` domain and the project's accounts (Weblate, Codecov, Coverity) | the IJHack organization                                                                     |

This list changes through a pull request, like the rest of this page.

## How decisions are made

- **Changes** reach `main` through pull requests only. A pull request is
  merged once CI and the automated review pass and a committer other than
  its last pusher has approved it; committers then merge their own. A pull
  request from outside the team is reviewed by a committer, who merges it.
  While only one committer is active, that committer merges once CI and
  the automated review pass. [CONTRIBUTING.md](CONTRIBUTING.md) has the
  details.
- **Direction** is discussed in issues. The [ROADMAP](ROADMAP.md) lists
  what is planned; it changes through pull requests like any other file.
- **Disagreements** are settled in the issue or pull request where they
  arise. When committers do not reach agreement, the maintainer decides.
- **Releases** are tagged with signed tags (signed with the maintainer's
  SSH key, checked with `git tag -v`) and built by the release
  workflow from that tag. Every release file comes with a detached GPG
  signature. The Windows files are to be code-signed through SignPath
  after the maintainer approves each request; until the SignPath
  Foundation issues the production certificate, the installer is unsigned
  (see the [code signing policy](https://qtpass.org/code-signing)).
- **Conduct** is covered by the [Code of Conduct](CODE_OF_CONDUCT.md); the
  maintainers enforce it.

## Continuity

More than one person can merge pull requests. If the maintainer becomes
unavailable, the committers continue the project and the IJHack
organization, which owns the repository, the site and the project's
accounts, appoints a new maintainer, who signs the releases from then on
with a key of their own, announced in SECURITY.md.
