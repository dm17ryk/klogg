"""The application's SVG images draw no text (#246).

Qt renders an SVG <text> with a font lookup on the GUI thread. A generic family such as
"sans-serif" is not a Windows font, so the first paint of such an icon made Qt populate every
fallback font family: on a PC with many fonts the main window stayed "(Not Responding)" for
seconds after the splash screen closed. Glyphs in icons are drawn as paths instead.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEXT_ELEMENT = re.compile(r"<\s*(?:svg:)?(?:text|tspan|textPath)\b", re.IGNORECASE)


class SvgIconsTest(unittest.TestCase):
    def test_application_svgs_have_no_text_elements(self):
        images = sorted((ROOT / "src").rglob("*.svg"))
        self.assertTrue(images, "no SVG images found under src/")
        offending = [str(path.relative_to(ROOT)) for path in images
                     if TEXT_ELEMENT.search(path.read_text(encoding="utf-8", errors="replace"))]
        self.assertEqual(offending, [], "SVG images with text (draw glyphs as paths): "
                         + ", ".join(offending))


if __name__ == "__main__":
    unittest.main()
