"""Dolly's private ReShade.ini: ReShade's own overlay key (Home by default) is
turned off so only Dolly's ReShade key opens the menu, without touching the
other [INPUT] keys or the rest of the file."""
from __future__ import annotations

from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

from dolly import reshade_setup


class OverlayKeyTests(unittest.TestCase):
    def prepare(self, text):
        folder = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, folder, ignore_errors=True)
        config = folder / "ReShade.ini"
        if text is not None:
            config.write_bytes(text.encode("utf-8"))
        with mock.patch.object(reshade_setup, "bundled_shader_paths", return_value=(None, None)), \
                mock.patch.object(reshade_setup, "bundled_preset", return_value=None):
            summary = reshade_setup.prepare_config(config)
        return summary, config.read_bytes().decode("utf-8")

    def test_default_home_key_is_turned_off_and_other_keys_kept(self):
        original = ("[GENERAL]\r\nPresetPath=x.ini\r\n\r\n[INPUT]\r\nKeyEffects=145,0,0,0\r\n"
                    "KeyOverlay=36,0,0,0\r\nKeyScreenshot=44,0,0,0\r\n\r\n[OVERLAY]\r\nTheme=dark\r\n")
        summary, text = self.prepare(original)
        self.assertTrue(summary["changed"])
        self.assertEqual(text, original.replace("KeyOverlay=36,0,0,0", "KeyOverlay=0,0,0,0"))

    def test_missing_key_and_missing_section_are_added(self):
        _summary, text = self.prepare("[INPUT]\nKeyEffects=145,0,0,0\n")
        self.assertEqual(text, "[INPUT]\nKeyEffects=145,0,0,0\nKeyOverlay=0,0,0,0\n")
        _summary, text = self.prepare("[GENERAL]\nPresetPath=x.ini\n")
        self.assertEqual(text, "[GENERAL]\nPresetPath=x.ini\n\n[INPUT]\nKeyOverlay=0,0,0,0\n")
        _summary, text = self.prepare(None)
        self.assertEqual(text, "[INPUT]\r\nKeyOverlay=0,0,0,0\r\n")

    def test_an_already_cleared_key_is_left_untouched(self):
        summary, text = self.prepare("[INPUT]\nKeyOverlay=0,0,0,0\n")
        self.assertFalse(summary["changed"])
        self.assertEqual(text, "[INPUT]\nKeyOverlay=0,0,0,0\n")


if __name__ == "__main__":
    unittest.main()
