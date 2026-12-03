#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for deps_watch: the parsers and the CVE match, without network."""

import importlib.util
import unittest
import unittest.mock
from datetime import datetime, timezone
from pathlib import Path

_PATH = Path(__file__).with_name("deps_watch.py")
_SPEC = importlib.util.spec_from_file_location("deps_watch", _PATH)
assert _SPEC is not None and _SPEC.loader is not None
deps_watch = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(deps_watch)


class ParserTest(unittest.TestCase):
    """Release listings to versions."""

    def test_qt_minors_keeps_qt6_only(self):
        """Qt 5 folders and other links are left out, sorted numerically."""
        index = '<a href="5.15/">x</a><a href="6.10/">x</a><a href="6.9/">x</a>'
        self.assertEqual(deps_watch.qt_minors(index), [(6, 9), (6, 10)])

    def test_newest_patch_is_numeric(self):
        """6.8.10 is newer than 6.8.9."""
        listing = '<a href="6.8.9/">x</a><a href="6.8.10/">x</a>'
        self.assertEqual(deps_watch.newest_patch((6, 8), listing), "6.8.10")
        self.assertEqual(deps_watch.newest_patch((6, 9), listing), "")

    def test_parse_swdb(self):
        """Only the listed keys, by their readable names."""
        text = "gnupg24_ver 2.4.9\nlibgcrypt_ver 1.12.4\nother_ver 1\n"
        expected = {"GnuPG 2.4": "2.4.9", "Libgcrypt": "1.12.4"}
        self.assertEqual(deps_watch.parse_swdb(text), expected)

    def test_newest_git_skips_release_candidates(self):
        """v2.56.0-rc1 is no release; v2.10.0 is newer than v2.9.5."""
        tags = [{"name": "v2.56.0-rc1"}, {"name": "v2.9.5"}, {"name": "v2.10.0"}]
        self.assertEqual(deps_watch.newest_git(tags), {"Git": "2.10.0"})
        self.assertEqual(deps_watch.newest_git([]), {})


class CveTest(unittest.TestCase):
    """Which CVEs are ours."""

    @staticmethod
    def container(vendor, product):
        """A CVE record container with one affected entry."""
        return {"affected": [{"vendor": vendor, "product": product}]}

    def test_watched_components(self):
        """Vendor or product of each watched component matches."""
        cases = [
            ("Qt", "qtbase", "qt"),
            ("n/a", "Libgcrypt", "gnupg"),
            ("git", "git", "git"),
            ("", "password-store", "pass"),
        ]
        for vendor, product, expected in cases:
            with self.subTest(vendor=vendor, product=product):
                found = deps_watch.watched_component(self.container(vendor, product))
                self.assertEqual(found, expected)

    def test_someone_elses_qt_product(self):
        """A product called "qt" from another vendor is not Qt itself."""
        match = deps_watch.watched_component
        self.assertIsNone(match(self.container("acme", "qt")))
        self.assertIsNone(match(self.container("acme", "widget")))
        self.assertEqual(match(self.container("", "qt")), "qt")

    def test_cve_title_falls_back_to_description(self):
        """No title: the English description, on one line, at most 160 chars."""
        container = {
            "descriptions": [
                {"lang": "de", "value": "Nein"},
                {"lang": "en", "value": "A  flaw\nin " + "x" * 200},
            ]
        }
        title = deps_watch.cve_title(container)
        self.assertTrue(title.startswith("A flaw in x"))
        self.assertEqual(len(title), 160)

    def test_recent_cve_ids(self):
        """Only deltas fetched after the cut, new and updated, valid ids."""
        deltas = [
            {
                "fetchTime": "2026-12-03T10:00:00.000Z",
                "new": [{"cveId": "CVE-2026-1001"}, {"cveId": "../x"}],
                "updated": [{"cveId": "CVE-2026-1002"}],
            },
            {
                "fetchTime": "2026-12-01T10:00:00.000Z",
                "new": [{"cveId": "CVE-2026-1003"}],
            },
        ]
        cut = datetime(2026, 12, 2, tzinfo=timezone.utc)
        found = deps_watch.recent_cve_ids(deltas, cut)
        self.assertEqual(found, {"CVE-2026-1001", "CVE-2026-1002"})

    def test_record_url_is_built_from_the_id(self):
        """The CVE list's folder layout; anything else is refused."""
        base = deps_watch.CVE_LIST + "/cves/"
        self.assertEqual(
            deps_watch.record_url("CVE-2026-139281"),
            base + "2026/139xxx/CVE-2026-139281.json",
        )
        short = deps_watch.record_url("CVE-2026-1234")
        self.assertEqual(short, base + "2026/1xxx/CVE-2026-1234.json")
        with self.assertRaises(ValueError):
            deps_watch.record_url("CVE-2026-1/../../x")

    def test_record_in_the_real_shape_matches(self):
        """The CNA's data sits under containers.cna."""
        record = {"containers": {"cna": self.container("GnuPG", "Libgcrypt")}}
        found = deps_watch.match_record("CVE-2026-1", record)
        self.assertEqual(found, ("CVE-2026-1", "gnupg", ""))

    def test_wireguard_is_not_pass(self):
        """zx2c4 also publishes WireGuard; pass is matched by product."""
        match = deps_watch.watched_component
        self.assertIsNone(match(self.container("zx2c4", "WireGuard")))
        self.assertEqual(match(self.container("zx2c4", "password-store")), "pass")


NOW = datetime(2026, 12, 3, 12, tzinfo=timezone.utc)
DELTAS = [
    {
        "fetchTime": "2026-12-03T10:00:00.000Z",
        "new": [{"cveId": "CVE-2026-1001"}, {"cveId": "CVE-2026-1002"}],
    }
]
RECORDS = {
    "CVE-2026-1001": {"containers": {"cna": {"affected": [{"product": "gpgme"}]}}},
    "CVE-2026-1002": {"containers": {"cna": {"affected": [{"product": "other"}]}}},
}


def fake_fetch(failing=()):
    """A fetch_json that serves DELTAS and RECORDS, and fails for failing."""

    def fetch(url):
        if url == deps_watch.DELTALOG:
            if "deltalog" in failing:
                raise OSError("down")
            return DELTAS
        cve_id = url.rsplit("/", 1)[1].removesuffix(".json")
        if cve_id in failing:
            raise OSError("timeout")
        return RECORDS[cve_id]

    return fetch


class CheckCvesTest(unittest.TestCase):
    """check_cves end to end, with the network replaced."""

    def run_check(self, state, failing=()):
        """check_cves at NOW with a fake fetch."""
        with unittest.mock.patch.object(deps_watch, "fetch_json", fake_fetch(failing)):
            return deps_watch.check_cves(state, NOW)

    def test_reports_a_watched_cve_once(self):
        """A new watched CVE is reported, then remembered."""
        state = {"cves": {}}
        lines = self.run_check(state)
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].startswith("NEW cve CVE-2026-1001 [gnupg]"))
        self.assertEqual(self.run_check(state), [])

    def test_a_failed_delta_log_keeps_the_window(self):
        """No delta log: an ERROR line, and the window keeps its start."""
        checked = "2026-12-01T12:00:00+00:00"
        state = {"cves": {}, "cves_checked": checked}
        lines = self.run_check(state, failing={"deltalog"})
        self.assertEqual(lines, ["ERROR cves: down"])
        self.assertEqual(state["cves_checked"], checked)

    def test_a_record_that_fails_is_tried_again(self):
        """An unfetched record is an ERROR line now and checked next run."""
        state = {"cves": {}}
        lines = self.run_check(state, failing={"CVE-2026-1001"})
        self.assertEqual(lines, ["ERROR cve CVE-2026-1001: timeout"])
        self.assertEqual(state["cves_retry"], ["CVE-2026-1001"])
        lines = self.run_check(state)
        self.assertEqual(len(lines), 1)
        self.assertEqual(state["cves_retry"], [])

    def test_window_starts_at_the_last_check(self):
        """Last check minus an hour, but never past the delta log's span."""
        window = deps_watch.cve_window
        checked = {"cves_checked": "2026-12-01T12:00:00+00:00"}
        an_hour_before = datetime(2026, 12, 1, 11, tzinfo=timezone.utc)
        self.assertEqual(window(checked, NOW, None), an_hour_before)
        old = {"cves_checked": "2026-01-01T00:00:00+00:00"}
        self.assertEqual(window(old, NOW, None), NOW - deps_watch.DELTALOG_SPAN)
        two_hours_ago = datetime(2026, 12, 3, 10, tzinfo=timezone.utc)
        self.assertEqual(window({}, NOW, 2), two_hours_ago)

    def test_old_ids_are_forgotten(self):
        """Ids seen before the delta log's span are dropped from the state."""
        state = {"cves": {"CVE-2020-0001": "2026-01-01T00:00:00+00:00"}}
        self.run_check(state)
        self.assertNotIn("CVE-2020-0001", state["cves"])
        self.assertIn("CVE-2026-1001", state["cves"])


class FetchTest(unittest.TestCase):
    """What fetch_bytes accepts."""

    def test_fetch_refuses_plain_http(self):
        """Only https URLs are fetched."""
        with self.assertRaises(ValueError):
            deps_watch.fetch_bytes("http://example.org/")


if __name__ == "__main__":
    unittest.main()
