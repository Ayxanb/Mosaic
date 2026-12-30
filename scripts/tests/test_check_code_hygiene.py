import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parents[1]
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import check_code_hygiene  # noqa: E402


class CheckCodeHygieneTests(unittest.TestCase):
    def test_detects_violations_and_ignores_clean_code(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "engine/src/sample"
            inc = root / "engine/include/mosaic/base"
            src.mkdir(parents=True)
            inc.mkdir(parents=True)

            # Allowed hash header should not trigger hash constant violation.
            (inc / "hash.hpp").write_text(
                "constexpr unsigned long long kFnv = 0xcbf29ce484222325ULL;\n",
                encoding="utf-8",
            )

            # Violating source file.
            (src / "bad.cpp").write_text(
                '#include "a.hpp"\n'
                '#include "a.hpp"\n'
                "void f() {\n"
                "  auto h = 0xcbf29ce484222325ULL;\n"
                '  std::fopen(p.string().c_str(), "rb");\n'
                "  const int x = 1;\n"
                "  int &y = const_cast<int &>(x);\n"
                '  throw std::runtime_error("x");\n'
                "}\n",
                encoding="utf-8",
            )

            # Clean source files: conditional includes and comments, and code in raw strings.
            (src / "generator.cpp").write_text(
                "#include <string>\n"
                'const char *kFirst = R"(#include <array>\n'
                "#include <vector>\n"
                ')";\n'
                'const char *kSecond = R"(#include <array>\n'
                "#include <vector>\n"
                ')";\n',
                encoding="utf-8",
            )
            (src / "good.cpp").write_text(
                "#ifdef WIN32\n"
                '#include "a.hpp"\n'
                "#else\n"
                '#include "a.hpp"\n'
                "#endif\n"
                "// throw const_cast 0xcbf29ce484222325\n"
                "int ok() { return 0; }\n",
                encoding="utf-8",
            )

            errors = check_code_hygiene.check_repo(root)
            self.assertEqual(len(errors), 5, msg="\n".join(errors))
            joined = "\n".join(errors)
            self.assertIn("duplicate #include", joined)
            self.assertIn("inline FNV-1a/SplitMix64", joined)
            self.assertIn("std::fopen", joined)
            self.assertIn("const_cast", joined)
            self.assertIn("raw 'throw'", joined)


if __name__ == "__main__":
    unittest.main()
