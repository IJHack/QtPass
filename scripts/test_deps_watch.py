#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for deps_watch: the parsers and the CVE match, without network."""

import importlib.util
import unittest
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
            ("zx2c4", "anything", "pass"),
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

    def test_recent_cve_links(self):
        """Only deltas fetched after the cut, new and updated alike."""
        deltas = [
            {
                "fetchTime": "2026-12-03T10:00:00.000Z",
                "new": [{"cveId": "CVE-1", "githubLink": "https://a/1"}],
                "updated": [{"cveId": "CVE-2", "githubLink": "https://a/2"}],
            },
            {
                "fetchTime": "2026-12-01T10:00:00.000Z",
                "new": [{"cveId": "CVE-3", "githubLink": "https://a/3"}],
            },
        ]
        cut = datetime(2026, 12, 2, tzinfo=timezone.utc)
        self.assertEqual(
            deps_watch.recent_cve_links(deltas, cut),
            {"CVE-1": "https://a/1", "CVE-2": "https://a/2"},
        )


class FetchTest(unittest.TestCase):
    """What fetch_bytes accepts."""

    def test_fetch_refuses_plain_http(self):
        """Only https URLs are fetched."""
        with self.assertRaises(ValueError):
            deps_watch.fetch_bytes("http://example.org/")


if __name__ == "__main__":
    unittest.main()
