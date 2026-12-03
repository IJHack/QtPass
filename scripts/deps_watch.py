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
the first run only records a baseline. A run within 23 hours of the last one
does nothing, so a job that runs more often can call this every time.

Only fixed https URLs are fetched (bandit B310).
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

# What a CVE's affected list must name (vendor or product, lower case).
WATCH = {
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
    "pass": {
        "vendors": {"zx2c4", "password-store"},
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


def watched_component(container: dict):
    """Which watched component a CVE's affected list names, or None."""
    for affected in container.get("affected", []):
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


def cve_title(container: dict) -> str:
    """A CVE's title, or else its English description, on one short line."""
    title = container.get("title") or next(
        (
            description["value"]
            for description in container.get("descriptions", [])
            if description.get("lang", "").startswith("en")
        ),
        "",
    )
    return " ".join(title.split())[:160]


def recent_cve_links(deltas: list, cut: datetime) -> dict:
    """CVE id -> record URL for each CVE added or changed after cut."""
    links = {}
    for delta in deltas:
        fetched = datetime.fromisoformat(delta["fetchTime"].replace("Z", "+00:00"))
        if fetched < cut:
            continue
        for change in delta.get("new", []) + delta.get("updated", []):
            links[change["cveId"]] = change["githubLink"]
    return links


def check_cve(item: tuple):
    """(id, component, title) when the CVE names a watched component."""
    cve_id, url = item
    try:
        record = fetch_json(url)
    except FETCH_ERRORS:
        return None
    container = record.get("containers", {}).get("container", {})
    name = watched_component(container)
    return (cve_id, name, cve_title(container)) if name else None


def new_cves(hours: float) -> list:
    """Watched CVEs added or changed in the last hours."""
    cut = datetime.now(timezone.utc) - timedelta(hours=hours)
    links = recent_cve_links(fetch_json(DELTALOG), cut)
    with ThreadPoolExecutor(16) as pool:
        return [found for found in pool.map(check_cve, links.items()) if found]


def default_state() -> Path:
    """$XDG_STATE_HOME/qtpass/deps-watch.json, or under ~/.local/state."""
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return Path(base) / "qtpass" / "deps-watch.json"


def load_state(path: Path) -> dict:
    """The saved state, or an empty one."""
    if path.exists():
        return json.loads(path.read_text(encoding="utf-8"))
    return {"releases": {}, "cves": []}


def check_releases(state: dict) -> list:
    """Report lines for new releases; updates state["releases"]."""
    lines = []
    releases = {}
    for source in (qt_releases, gnupg_releases, git_release):
        try:
            releases.update(source())
        except FETCH_ERRORS as error:  # one source down must not hide the rest
            lines.append(f"ERROR {source.__name__}: {error}")
    first = not state["releases"]
    for name, version in sorted(releases.items()):
        old = state["releases"].get(name)
        if old != version:
            if not first:
                lines.append(f"NEW release {name} {version} (was {old or '-'})")
            state["releases"][name] = version
    if first:
        pairs = sorted(releases.items())
        listed = ", ".join(f"{name} {version}" for name, version in pairs)
        lines.append("BASELINE " + listed)
    return lines


def check_cves(state: dict, hours: float) -> list:
    """Report lines for new CVEs; updates state["cves"]."""
    lines = []
    try:
        found = new_cves(hours)
    except CVE_ERRORS as error:
        return [f"ERROR cves: {error}"]
    for cve_id, name, title in found:
        if cve_id not in state["cves"]:
            link = "https://www.cve.org/CVERecord?id=" + cve_id
            lines.append(f"NEW cve {cve_id} [{name}] {title} {link}")
            state["cves"].append(cve_id)
    return lines


def main() -> int:
    """Run the watch and print what is new."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--state", type=Path, default=default_state())
    parser.add_argument("--hours", type=float, default=26, help="CVE look-back")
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

    for line in check_releases(state) + check_cves(state, args.hours):
        print(line)

    if not args.dry_run:
        args.state.parent.mkdir(parents=True, exist_ok=True)
        text = json.dumps(state, indent=1, sort_keys=True) + "\n"
        args.state.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
