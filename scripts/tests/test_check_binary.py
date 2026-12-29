import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import check_binary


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
