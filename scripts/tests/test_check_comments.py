import sys
import unittest
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parents[1]
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import check_comments  # noqa: E402


def rules(text: str) -> list[tuple[int, str]]:
    return [(line, rule) for line, rule, _ in check_comments.find_banned_comments(text)]


class TypographyTests(unittest.TestCase):
    def test_rejects_typography_in_comments_and_strings(self) -> None:
        for char in (
            "\u2013\u2014\u2015\u2018\u2019\u201c\u201d\u2022\u2026\u2190\u2192\u2194\u2212"
        ):
            with self.subTest(char=ascii(char)):
                source = f'// a {char} b\nauto s = "{char}";\n'
                self.assertEqual(
                    rules(source),
                    [(1, "non-ASCII typography"), (2, "non-ASCII typography")],
                )

    def test_accepts_accented_names_and_maths(self) -> None:
        source = (
            "// L\u00ea et al., 90\u00b0, \u2248 1ms, \u0394phase, \u00d7 2, \u2265 0\n"
            "// Ch\u00e2teau, \u00c2ge, S\u00c3O\n"
        )
        self.assertEqual(rules(source), [])


class MojibakeTests(unittest.TestCase):
    def test_rejects_utf8_decoded_with_a_legacy_codec(self) -> None:
        originals = ("\u2192", "\u2026", "\u00b0", "\u00e9", "\U0001f600")
        for original in originals:
            for codec in ("cp1252", "latin-1"):
                with self.subTest(original=ascii(original), codec=codec):
                    garbled = original.encode("utf-8").decode(codec, errors="ignore")
                    self.assertIn((1, "mojibake"), rules(f"// {garbled}\n"))

    def test_rejects_double_encoded_text_in_a_string_literal(self) -> None:
        garbled = "\u2192".encode("utf-8").decode("cp1252")
        garbled = garbled.encode("utf-8").decode("cp1252", errors="ignore")
        self.assertIn((2, "mojibake"), rules(f'int a;\nauto s = "{garbled}";\n'))


if __name__ == "__main__":
    unittest.main()
