#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
"""QtPass dependency watch: new releases and new CVEs of what QtPass uses.

Prints one line per item that is new since the last run, and nothing when
there is nothing new:

    NEW release <name> <version> (was <old version>)
    NEW cve <CVE id> [<component>] <title> <link>
    ERROR <source>: <reason>

Watched: the newest Qt 6 minor and the 6.8 line, GnuPG and its libraries,
Git, and CVEs whose affected list names Qt, GnuPG (or its libraries), Git
or pass. The daily job opens an issue, labelled "dependencies", per NEW line.

What was seen is kept in a JSON state file, so each item is reported once;
the first run only records a baseline. CVEs are read from the last check of
the delta log that worked, so a failed run loses nothing. A run within 23
hours of the last one does nothing, so a job that runs more often can call
this every time.

Only https URLs made here are fetched: fixed ones, and CVE records whose
address is built from a checked CVE id (bandit B310).
"""

from __future__ import annotations

import argparse
import gzip
import json
import os
import re
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
from pathlib import Path

USER_AGENT = {"User-Agent": "qtpass-deps-watch", "Accept-Encoding": "gzip"}
CVE_LIST = "https://raw.githubusercontent.com/CVEProject/cvelistV5/main"
DELTALOG = CVE_LIST + "/cves/deltaLog.json"
QT_RELEASES = "https://download.qt.io/official_releases/qt/"
GNUPG_SWDB = ("https://versions.gnupg.org/swdb.lst", "https://gnupg.org/swdb.lst")
GIT_TAGS = "https://api.github.com/repos/git/git/tags?per_page=50"
MIN_QT = (6, 8)
FETCH_ERRORS = (OSError, ValueError)
CVE_ERRORS = (OSError, ValueError, KeyError)
# What a malformed record can raise while it is read.
RECORD_ERRORS = (OSError, ValueError, KeyError, TypeError, AttributeError)
MAX_TRIES = 3
CVE_ID_RE = re.compile(r"CVE-(\d{4})-(\d{4,})")
DELTALOG_SPAN = timedelta(days=29)  # the delta log holds 30 days
# A reported CVE comes back through the delta log whenever its record
# changes, so it is remembered for much longer than the log's span.
REMEMBER = timedelta(days=365)
FIRST_LOOK_BACK = timedelta(hours=26)
OVERLAP = timedelta(hours=1)

# What a CVE's affected list must name (vendor or product, lower case).
WATCH: dict[str, dict[str, set[str]]] = {
    "qt": {
        "vendors": {"qt", "the qt company", "qt project", "qt-project"},
        "products": {"qt", "qtbase", "qt base", "qtsvg", "qtnetwork"},
    },
    "gnupg": {
        "vendors": {"gnupg", "gnu privacy guard", "g10code", "g10 code"},
        "products": {
            "gnupg",
            "gpg",
            "gnupg2",
            "libgcrypt",
            "gpgme",
            "libgpg-error",
            "pinentry",
            "libksba",
            "ntbtls",
        },
    },
    "git": {"vendors": {"git", "git-scm", "git project"}, "products": {"git"}},
    # zx2c4 also publishes WireGuard, so pass is matched by product only.
    "pass": {
        "vendors": set(),
        "products": {"pass", "password-store", "password store"},
    },
}
GNUPG_NAMES = {
    "gnupg26_ver": "GnuPG 2.5/2.6",
    "gnupg24_ver": "GnuPG 2.4",
    "libgcrypt_ver": "Libgcrypt",
    "gpgme_ver": "GPGME",
    "pinentry_ver": "Pinentry",
    "libgpg_error_ver": "Libgpg-error",
}


def fetch_bytes(url: str) -> bytes:
    """The body of an https URL, gunzipped where the server compressed it."""
    if not url.startswith("https://"):
        raise ValueError("not an https URL: " + url)
    request = urllib.request.Request(url, headers=USER_AGENT)
    with urllib.request.urlopen(request, timeout=60) as response:  # nosec B310
        # urlopen follows redirects, also to plain http.
        if not response.geturl().startswith("https://"):
            raise ValueError("redirected away from https: " + response.geturl())
        body = response.read()
        if response.headers.get("Content-Encoding") == "gzip":
            body = gzip.decompress(body)
    return body


def fetch_text(url: str) -> str:
    """The body of an https URL as text."""
    return fetch_bytes(url).decode("utf-8", "replace")


def fetch_json(url: str):
    """The body of an https URL as parsed JSON."""
    return json.loads(fetch_bytes(url))


def qt_minors(index: str) -> list:
    """The Qt 6 minor versions an official_releases/qt/ listing links to."""
    links = re.findall(r'href="(\d+)\.(\d+)/"', index)
    found = {(int(major), int(minor)) for major, minor in links}
    return sorted(minor for minor in found if minor[0] == 6)


def newest_patch(minor: tuple, listing: str) -> str:
    """The newest x.y.z a listing of one minor's folder links to, or ""."""
    pattern = rf'href="{minor[0]}\.{minor[1]}\.(\d+)/"'
    patches = sorted(int(patch) for patch in re.findall(pattern, listing))
    return f"{minor[0]}.{minor[1]}.{patches[-1]}" if patches else ""


def qt_releases() -> dict:
    """Newest patch of the newest Qt 6 minor, and of QtPass's minimum minor."""
    out: dict[str, str] = {}
    minors = qt_minors(fetch_text(QT_RELEASES))
    if not minors:
        return out
    for minor in sorted({minors[-1], MIN_QT}):
        # Open-source patches of an LTS line leave official_releases once
        # it goes commercial-only, so a missing folder is no error.
        try:
            listing = fetch_text(f"{QT_RELEASES}{minor[0]}.{minor[1]}/")
        except FETCH_ERRORS:
            continue
        version = newest_patch(minor, listing)
        if version:
            out[f"Qt {minor[0]}.{minor[1]}"] = version
    return out


def parse_swdb(text: str) -> dict:
    """GnuPG and its libraries from the GnuPG software database."""
    out: dict[str, str] = {}
    for line in text.splitlines():
        key, _, value = line.partition(" ")
        if key in GNUPG_NAMES and value.strip():
            out[GNUPG_NAMES[key]] = value.strip()
    return out


def gnupg_releases() -> dict:
    """GnuPG and its libraries, from the first database mirror that answers."""
    for url in GNUPG_SWDB:
        try:
            return parse_swdb(fetch_text(url))
        except FETCH_ERRORS:
            continue
    raise OSError("no GnuPG software database reachable")


def newest_git(tags: list) -> dict:
    """The newest vX.Y.Z tag (no release candidates) of a tag list."""
    versions = []
    for tag in tags:
        match = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)", tag.get("name", ""))
        if match:
            versions.append(tuple(map(int, match.groups())))
    if not versions:
        return {}
    return {"Git": ".".join(str(part) for part in max(versions))}


def git_release() -> dict:
    """The newest Git release."""
    return newest_git(fetch_json(GIT_TAGS))


def watched_component(cna: dict):
    """Which watched component a CVE's affected list names, or None."""
    for affected in cna.get("affected", []):
        vendor = (affected.get("vendor") or "").strip().lower()
        product = (affected.get("product") or "").strip().lower()
        for name, watch in WATCH.items():
            if vendor not in watch["vendors"] and product not in watch["products"]:
                continue
            # "qt" as a product of another vendor is someone else's Qt app.
            foreign = vendor and vendor not in watch["vendors"]
            if name == "qt" and product == "qt" and foreign:
                continue
            return name
    return None


def cve_title(cna: dict) -> str:
    """A CVE's title, or else its English description, on one short line."""
    title = cna.get("title") or next(
        (
            description["value"]
            for description in cna.get("descriptions", [])
            if description.get("lang", "").startswith("en")
        ),
        "",
    )
    return " ".join(title.split())[:160]


def default_state() -> Path:
    """$XDG_STATE_HOME/qtpass/deps-watch.json, or under ~/.local/state."""
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return Path(base) / "qtpass" / "deps-watch.json"


def load_state(path: Path) -> dict:
    """The saved state, or an empty one; older layouts are brought up to date."""
    state = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
    now = datetime.now(timezone.utc).isoformat(timespec="seconds")
    if isinstance(state.get("cves"), list):  # before the dates were kept
        state["cves"] = {cve_id: now for cve_id in state["cves"]}
    if isinstance(state.get("cves_retry"), list):  # before tries were counted
        state["cves_retry"] = {cve_id: 1 for cve_id in state["cves_retry"]}
    if "baselined" not in state:  # before the flag: a filled map was one
        state["baselined"] = bool(state.get("releases"))
    state.setdefault("releases", {})
    state.setdefault("cves", {})
    return state


def save_state(path: Path, state: dict) -> None:
    """Write the state through a temporary file, so a crash leaves the old."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    text = json.dumps(state, indent=1, sort_keys=True) + "\n"
    temporary.write_text(text, encoding="utf-8")
    os.replace(temporary, path)


def check_releases(state: dict) -> list:
    """Report lines for new releases; updates state["releases"]."""
    lines = []
    releases = {}
    for source in (qt_releases, gnupg_releases, git_release):
        try:
            releases.update(source())
        except FETCH_ERRORS as error:  # one source down must not hide the rest
            lines.append(f"ERROR {source.__name__}: {error}")
    # The baseline is done after a run in which every source answered, so a
    # first run with a source down does not make its versions "new" later.
    first = not state.get("baselined")
    for name, version in sorted(releases.items()):
        old = state["releases"].get(name)
        if old != version:
            if not first:
                lines.append(f"NEW release {name} {version} (was {old or '-'})")
            state["releases"][name] = version
    if first and not lines:
        pairs = sorted(releases.items())
        listed = ", ".join(f"{name} {version}" for name, version in pairs)
        lines.append("BASELINE " + listed)
        state["baselined"] = True
    return lines


def parse_time(text: str) -> datetime:
    """A timestamp from the delta log or the state, as an aware datetime."""
    return datetime.fromisoformat(text.replace("Z", "+00:00"))


def record_url(cve_id: str) -> str:
    """Where the CVE list keeps a record: cves/<year>/<number less 3>xxx/."""
    match = CVE_ID_RE.fullmatch(cve_id)
    if not match:
        raise ValueError("not a CVE id: " + cve_id)
    year, number = match.groups()
    return f"{CVE_LIST}/cves/{year}/{number[:-3]}xxx/{cve_id}.json"


def recent_cve_ids(deltas: list, since: datetime) -> set:
    """Ids of the CVEs added or changed after since (ill-formed ids skipped)."""
    ids = set()
    for delta in deltas:
        if parse_time(delta["fetchTime"]) < since:
            continue
        for change in delta.get("new", []) + delta.get("updated", []):
            cve_id = str(change.get("cveId", ""))
            if CVE_ID_RE.fullmatch(cve_id):
                ids.add(cve_id)
    return ids


def match_record(cve_id: str, record: dict):
    """(id, component, title) when the record names a watched component."""
    cna = record.get("containers", {}).get("cna", {})
    name = watched_component(cna)
    return (cve_id, name, cve_title(cna)) if name else None


def check_cve(cve_id: str) -> tuple:
    """(match or None, error or "") for one CVE id."""
    try:
        return match_record(cve_id, fetch_json(record_url(cve_id))), ""
    except RECORD_ERRORS as error:  # one bad record must not stop the rest
        return None, f"{type(error).__name__}: {error}"


def cve_window(state: dict, now: datetime, hours) -> datetime:
    """From when to read the delta log: --hours, else the last good check."""
    if hours is not None:
        return now - timedelta(hours=hours)
    checked = state.get("cves_checked")
    since = parse_time(checked) - OVERLAP if checked else now - FIRST_LOOK_BACK
    return max(since, now - DELTALOG_SPAN)


def check_cves(state: dict, now: datetime, hours=None) -> list:
    """Report lines for new CVEs; updates the CVE part of the state.

    The window starts at the last check that read the delta log, so a failed
    run loses nothing; a record that could not be fetched is reported and
    tried again next run.
    """
    since = cve_window(state, now, hours)
    try:
        ids = recent_cve_ids(fetch_json(DELTALOG), since)
    except CVE_ERRORS as error:
        return [f"ERROR cves: {error}"]
    tries = state.get("cves_retry", {})
    todo = sorted(ids | set(tries))
    seen = state.setdefault("cves", {})
    lines = []
    state["cves_retry"] = {}
    for cve_id, (found, problem) in zip(todo, check_all(todo)):
        if problem:
            lines.append(note_failure(state, tries, cve_id, problem))
        elif found and cve_id not in seen:
            lines.append(new_cve_line(*found))
            seen[cve_id] = now.isoformat(timespec="seconds")
    # A short --hours window must not skip what lies between it and the
    # last check.
    if since <= cve_window(state, now, None):
        state["cves_checked"] = now.isoformat(timespec="seconds")
    forget_old(seen, now)
    return lines


def check_all(cve_ids: list) -> list:
    """check_cve for each id, a few at a time."""
    with ThreadPoolExecutor(4) as pool:  # more draws HTTP 429 from GitHub
        return list(pool.map(check_cve, cve_ids))


def note_failure(state: dict, tries: dict, cve_id: str, problem: str) -> str:
    """Keep a failed id for the next run, up to MAX_TRIES; the ERROR line."""
    tried = tries.get(cve_id, 0) + 1
    if tried >= MAX_TRIES:
        return f"ERROR cve {cve_id}: {problem}; given up"
    state["cves_retry"][cve_id] = tried
    return f"ERROR cve {cve_id}: {problem}"


def new_cve_line(cve_id: str, name: str, title: str) -> str:
    """The report line for a new watched CVE."""
    link = "https://www.cve.org/CVERecord?id=" + cve_id
    return f"NEW cve {cve_id} [{name}] {title} {link}"


def forget_old(seen: dict, now: datetime) -> None:
    """Drop ids reported more than a year ago."""
    for cve_id, when in list(seen.items()):
        if parse_time(when) < now - REMEMBER:
            del seen[cve_id]


def main() -> int:
    """Run the watch and print what is new."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--state", type=Path, default=default_state())
    parser.add_argument("--hours", type=float, help="CVE look-back, in hours")
    parser.add_argument("--dry-run", action="store_true", help="do not save state")
    parser.add_argument("--force", action="store_true", help="ignore the 23 hours")
    args = parser.parse_args()

    state = load_state(args.state)
    now = datetime.now(timezone.utc)
    last = str(state.get("last_run") or "")
    recent = bool(last) and now - datetime.fromisoformat(last) < timedelta(hours=23)
    if recent and not args.force:
        return 0
    state["last_run"] = now.isoformat(timespec="seconds")

    for line in check_releases(state) + check_cves(state, now, args.hours):
        print(line)

    if not args.dry_run:
        save_state(args.state, state)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
