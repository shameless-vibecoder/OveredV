#!/usr/bin/env python3
"""Unit tests for scripts/extract_release_notes.py."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import extract_release_notes as ern  # noqa: E402

SAMPLE_CHANGELOG = """\
# Changelog

## [v0.1.10-alpha] - 2026-12-10

- Tenth alpha note.

---

## [v0.1.1-alpha] - 2026-12-05

### Setup
- Added ISO extraction.
- Added Sony Update 01.03 auto-install.

---

## v0.1.0-alpha

- Initial release.
"""


class ExtractReleaseNotesTests(unittest.TestCase):
    def test_extracts_exact_bracketed_tag_without_prefix_collision(self) -> None:
        sec = ern.extract_changelog_section(SAMPLE_CHANGELOG, "v0.1.1-alpha")
        self.assertIsNotNone(sec)
        assert sec is not None
        self.assertIn("Added ISO extraction.", sec)
        self.assertNotIn("Tenth alpha note.", sec)
        self.assertNotIn("Initial release.", sec)

    def test_extracts_unbracketed_last_section(self) -> None:
        sec = ern.extract_changelog_section(SAMPLE_CHANGELOG, "v0.1.0-alpha")
        self.assertEqual(sec, "- Initial release.")

    def test_returns_none_for_missing_tag(self) -> None:
        self.assertIsNone(ern.extract_changelog_section(SAMPLE_CHANGELOG, "v9.9.9-alpha"))

    def test_compose_includes_patch_notes_and_disclaimer(self) -> None:
        doc = ern.compose_release_notes("v0.1.1-alpha", SAMPLE_CHANGELOG)
        self.assertTrue(doc.startswith("## Patch Notes — OveredV `v0.1.1-alpha`"))
        self.assertIn("Added ISO extraction.", doc)
        self.assertIn("CachyOS", doc)
        self.assertIn("SteamOS", doc)
        self.assertIn("Clean-Room Notice", doc)

    def test_fallback_uses_preceding_reachable_tag(self) -> None:
        with patch.object(
            ern.subprocess,
            "check_output",
            side_effect=["v0.1.7-alpha\n", "- Fix menu navigation (abc1234)\n"],
        ) as run:
            out = ern.fallback_git_notes("v0.1.8-alpha", Path("."))
            self.assertEqual(out, "- Fix menu navigation (abc1234)")
            self.assertIn("HEAD^", run.call_args_list[0].args[0])
            self.assertEqual(run.call_args_list[1].args[0][-1], "v0.1.7-alpha..HEAD")

    def test_repo_changelog_has_all_released_versions(self) -> None:
        repo_root = Path(__file__).resolve().parent.parent
        changelog = (repo_root / "CHANGELOG.md").read_text(encoding="utf-8")
        for tag in (
            "v0.2.6-beta",
            "v0.2.5-beta",
            "v0.2.4-beta",
            "v0.2.3-beta",
            "v0.2.2-beta",
            "v0.2.1-beta",
            "v0.2.0-beta",
            "v0.1.8-alpha",
            "v0.1.7-alpha",
            "v0.1.6-alpha",
            "v0.1.5-alpha",
            "v0.1.4-alpha",
            "v0.1.3-alpha",
            "v0.1.2-alpha",
            "v0.1.1-alpha",
            "v0.1.0-alpha",
        ):
            sec = ern.extract_changelog_section(changelog, tag)
            self.assertIsNotNone(sec, f"Missing CHANGELOG.md section for {tag}")
            assert sec is not None
            self.assertGreater(len(sec), 20, f"CHANGELOG.md section too short for {tag}")


if __name__ == "__main__":
    unittest.main()
