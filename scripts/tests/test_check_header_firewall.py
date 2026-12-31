import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_header_firewall as firewall

COMPILER = firewall.detect_cxx_compiler()
HEADERS = ("mosaic/a.hpp", "mosaic/b.hpp")


@unittest.skipUnless(COMPILER, "no C++ compiler")
class HeaderFirewallCacheTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.include = self.root / "engine/include"
        self.write("engine/include/mosaic/a.hpp", '#pragma once\n#include "mosaic/dep.hpp"\n')
        self.write("engine/include/mosaic/dep.hpp", "#pragma once\n#include <vendor.hpp>\n")
        self.write("engine/include/mosaic/b.hpp", "#pragma once\n#include <mosaic/gen.hpp>\n")
        self.write("engine/include/mosaic/gen.hpp.in", "#pragma once\n// @PROJECT_VERSION@\n")
        self.write("vendor/vendor.hpp", "#pragma once\n")
        self.write("VERSION", "1.2.3\n")
        patcher = mock.patch.multiple(
            firewall,
            ROOT=self.root,
            INCLUDE_DIR=self.include,
            VERSION_FILE=self.root / "VERSION",
            CACHE_DIR=self.root / "build/cache",
            VENDOR_INCLUDE_DIRS=(self.root / "vendor",),
            HEADER_TEMPLATES=("mosaic/gen.hpp.in",),
        )
        patcher.start()
        self.addCleanup(patcher.stop)

    def write(self, name, text):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")

    def run_check(self):
        """Return (compiled headers, leaks, errors)."""
        with mock.patch.object(firewall, "check", wraps=firewall.check) as check:
            leaks, errors, reused = firewall.check_headers(COMPILER, HEADERS)
        compiled = sorted(call.args[1] for call in check.call_args_list)
        self.assertEqual(reused, len(HEADERS) - len(compiled))
        return compiled, leaks, errors

    def warm(self):
        self.assertEqual(self.run_check(), (list(HEADERS), set(), []))
        self.assertEqual(self.run_check(), ([], set(), []))

    def test_edit_recompiles_only_headers_that_include_the_file(self):
        self.warm()
        for name in ("engine/include/mosaic/dep.hpp", "vendor/vendor.hpp"):
            with self.subTest(name=name):
                self.write(name, (self.root / name).read_text(encoding="utf-8") + "// edit\n")
                self.assertEqual(self.run_check()[0], ["mosaic/a.hpp"])

    def test_generated_header_change_recompiles_its_includer(self):
        self.warm()
        self.write("VERSION", "1.2.4\n")
        self.assertEqual(self.run_check()[0], ["mosaic/b.hpp"])

    def test_added_or_removed_include_root_file_recompiles_everything(self):
        self.warm()
        self.write("vendor/new.hpp", "")
        self.assertEqual(self.run_check()[0], list(HEADERS))
        (self.root / "vendor/new.hpp").unlink()
        self.assertEqual(self.run_check()[0], list(HEADERS))

    def test_flag_change_recompiles_everything(self):
        self.warm()
        with mock.patch.dict(os.environ, {"MOSAIC_FIREWALL_CXXFLAGS": "-DCHANGED"}):
            self.assertEqual(self.run_check()[0], list(HEADERS))

    def test_compiler_or_script_change_changes_the_fingerprint(self):
        generated = self.root / "build/generated"
        generated.mkdir(parents=True)
        before = firewall.fingerprint(COMPILER, generated, firewall.FileHashes())
        real_run = firewall.subprocess.run

        def upgraded(*args, **kwargs):
            result = real_run(*args, **kwargs)
            result.stderr += "another version"
            return result

        with mock.patch.object(firewall.subprocess, "run", upgraded):
            self.assertNotEqual(
                before, firewall.fingerprint(COMPILER, generated, firewall.FileHashes())
            )
        self.write("script.py", "changed")
        with mock.patch.object(firewall, "__file__", str(self.root / "script.py")):
            self.assertNotEqual(
                before, firewall.fingerprint(COMPILER, generated, firewall.FileHashes())
            )

    def test_compile_errors_are_reported_from_cache(self):
        self.write("engine/include/mosaic/dep.hpp", "#pragma once\n#error broken\n")
        compiled, _, errors = self.run_check()
        self.assertEqual(compiled, list(HEADERS))
        self.assertIn("mosaic/a.hpp failed syntax check", errors)
        self.assertEqual(self.run_check(), ([], set(), errors))
        self.write("engine/include/mosaic/dep.hpp", "#pragma once\n")
        self.assertEqual(self.run_check(), (["mosaic/a.hpp"], set(), []))

    def test_leaks_are_reported_from_cache(self):
        self.write("vendor/SDL3/SDL.h", "#pragma once\n")
        self.write("vendor/vendor.hpp", "#pragma once\n#include <SDL3/SDL.h>\n")
        leak = {"mosaic/a.hpp /SDL3/"}
        self.assertEqual(self.run_check(), (list(HEADERS), leak, []))
        self.assertEqual(self.run_check(), ([], leak, []))

    def test_missing_include_is_not_cached(self):
        self.write("engine/include/mosaic/dep.hpp", "#pragma once\n#include <absent.hpp>\n")
        self.run_check()
        compiled, _, errors = self.run_check()
        self.assertEqual(compiled, ["mosaic/a.hpp"])
        self.assertTrue(errors)

    def test_corrupt_entry_is_recompiled(self):
        self.warm()
        firewall.cache_entry_path("mosaic/a.hpp").write_text("{", encoding="utf-8")
        self.assertEqual(self.run_check()[0], ["mosaic/a.hpp"])


if __name__ == "__main__":
    unittest.main()
