# SPDX-License-Identifier: GPL-3.0-or-later
# Checks of the shipped content in content/, which may change only together with them.
import contextlib
import io
import tempfile
import unittest
from pathlib import Path

import pixelart

CONTENT = Path(__file__).resolve().parent.parent / "content"
PLAYLISTS = CONTENT / "playlists"


def animations(playlist):
    return {item["animation"] for item in playlist["items"]}


class DefaultPlaylistTest(unittest.TestCase):
    def test_default_plays_none_of_the_christmas_animations(self):
        # A board on firmware 1.1.0 knows no schedule and plays `default` all year, so `default` is an all-year mix
        # without the Christmas animations. The `seasons` schedule plays `christmas` in its season.
        default = pixelart.load_source(PLAYLISTS / "default.yaml")
        christmas = pixelart.load_source(PLAYLISTS / "christmas.yaml")
        self.assertEqual(default["name"], "Default")
        self.assertEqual(default["canvas"], christmas["canvas"])
        self.assertTrue(animations(default))
        self.assertEqual(animations(default) & animations(christmas), set())


class DefaultSetSpaceTest(unittest.TestCase):
    def test_the_default_set_of_the_content_fits_the_board_partition(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                code = pixelart.build(CONTENT, out, False)
            self.assertEqual(code, 0, stderr.getvalue())
            self.assertIn("playlists/default.json", pixelart.default_set(out))


if __name__ == "__main__":
    unittest.main()
