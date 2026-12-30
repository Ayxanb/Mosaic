import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import check_binary


class EmbeddedPathTests(unittest.TestCase):
    def test_names_the_whole_string(self):
        data = b"\x7fELF\0/work/repo/VULKAN_SDK/lib:$ORIGIN\0rest"
        found = check_binary.embedded_path(data, {"/work/repo"})
        self.assertEqual(found, "/work/repo/VULKAN_SDK/lib:$ORIGIN")

    def test_finds_wide_strings_and_nothing_else(self):
        data = b"\0\0" + "C:/repo/a.cpp\0".encode("utf-16-le") + b"x"
        self.assertEqual(check_binary.embedded_path(data, {"C:/repo"}), "C:/repo/a.cpp")
        self.assertIsNone(check_binary.embedded_path(data, {"D:/repo"}))


class ForbiddenNameTests(unittest.TestCase):
    def test_engine_names_are_still_declared(self):
        include = ROOT / "engine/include/mosaic"
        names = {
            name.removesuffix("::")
            for name in check_binary.DEVELOPMENT + check_binary.HEADLESS
            if name.startswith("mosaic::")
        }
        self.assertTrue(names)
        text = "\n".join(
            path.read_text(encoding="utf-8") for path in sorted(include.rglob("*.hpp"))
        ).lower()
        for name in sorted(names):
            namespace, _, type_name = name.rpartition("::")
            with self.subTest(name=name):
                self.assertRegex(text, rf"namespace {re.escape(namespace)}\b")
                self.assertRegex(text, rf"\b(?:class|struct)\s+(?:\w+_api\s+)?{type_name}\b")


if __name__ == "__main__":
    unittest.main()
