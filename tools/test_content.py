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


class DefaultPlaylistTest(unittest.TestCase):
    def test_default_plays_the_items_of_christmas(self):
        # A board on firmware 1.1.0 knows no schedule and plays `default`; new content uses `christmas`. The two must
        # play the same, until removing `default` is decided on its own.
        default = pixelart.load_source(PLAYLISTS / "default.yaml")
        christmas = pixelart.load_source(PLAYLISTS / "christmas.yaml")
        self.assertEqual(default["name"], "Default")
        for key in ("canvas", "items"):
            self.assertEqual(default[key], christmas[key], key)
        self.assertEqual(set(default) - {"name"}, set(christmas) - {"name"})


class DefaultSetSpaceTest(unittest.TestCase):
    def test_the_default_set_of_the_content_fits_the_board_partition(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                pixelart.build(CONTENT, out, False)
            files = pixelart.default_set(out)
            self.assertIn("playlists/default.json", files)
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                code = pixelart.check_default_set_space(out, files)
            self.assertEqual(code, 0, stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
