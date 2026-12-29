"""Regression tests for the architecture gates themselves."""

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import _common
import check_comments
import check_docs
import check_header_firewall
import check_layering
import check_tree_hygiene


class LayeringTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.root_patch = patch.object(check_layering, "ROOT", self.root)
        self.root_patch.start()
        self.addCleanup(self.directory.cleanup)
        self.addCleanup(self.root_patch.stop)

    def file(self, relative, content):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return path

    def run_gate(self, *arguments):
        with patch.object(
            sys, "argv", ["check_layering.py", *arguments]
        ), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(
            io.StringIO()
        ):
            return check_layering.main()

    def test_private_input_is_registered_and_upward_dependencies_fail(self):
        self.file("engine/src/input/actions.cpp", '#include "mosaic/gfx/pass.hpp"\n')
        self.assertEqual(self.run_gate("--strict", "all"), 1)

    def test_inline_headers_are_checked(self):
        self.file(
            "engine/include/mosaic/ecs/extra.inl", '#include "mosaic/rhi/device.hpp"\n'
        )
        self.assertEqual(self.run_gate("--strict", "all"), 1)

    def test_new_unknown_modules_fail_instead_of_being_silently_skipped(self):
        self.file("engine/src/unregistered/file.cpp", "void Function() {}\n")
        self.assertEqual(self.run_gate("--strict", "all"), 1)

    def test_private_feature_cycles_are_rejected(self):
        self.file(
            "engine/src/gfx_3d/a.cpp", '#include "mosaic/audio/components.hpp"\n'
        )
        self.file("engine/src/audio/a.cpp", '#include "mosaic/gfx_3d/components.hpp"\n')
        self.assertEqual(self.run_gate("--strict", "all"), 1)

    def test_downward_include_passes(self):
        self.file("engine/src/physics/a.cpp", "#include <mosaic/ecs/transforms.hpp>\n")
        self.assertEqual(self.run_gate(), 0)

    def test_edge_rules(self):
        self.assertIsNone(check_layering.edge_error("gfx_3d", "rhi"))
        for src, dst in (("app", "ecs"), ("physics", "audio"), ("ecs", "rhi")):
            self.assertIn("modules.json", check_layering.edge_error(src, dst))

    def test_module_table_lists_requirements_first(self):
        with self.assertRaisesRegex(ValueError, "not listed above"):
            check_layering.allowed_edges(
                [{"name": "a", "requires": ["b"]}, {"name": "b", "requires": ["a"]}]
            )

    def test_missing_module_registrations_are_named(self):
        modules = [
            {"name": "rhi", "graphics": True, "requires": []},
            {"name": "net", "requires": ["rhi"]},
        ]
        export = "#define MOSAIC_RHI_API X\n"
        catalog = "| `mosaic::rhi` | x |\n"
        diagram = "### Acyclic Dependency DAG\n```mermaid\n  rhi --> old & net\n```\n"
        errors = "\n".join(
            check_layering.table_errors(modules, export, catalog, diagram)
        )
        for expected in (
            "MOSAIC_NET_API is missing",
            "no row for mosaic::net",
            "only graphics modules may",
            "lacks net --> rhi",
            "draws rhi --> old",
        ):
            self.assertIn(expected, errors)

    def test_graphics_directory_is_dissolved_and_gfx_cannot_depend_on_ecs(self):
        self.assertIsNotNone(check_layering.edge_error("gfx", "ecs"))
        self.assertFalse((_common.ROOT / "engine/src/graphics").exists())
        self.assertFalse((_common.ROOT / "engine/include/mosaic/graphics").exists())
        self.assertFalse((_common.ROOT / "engine/src/world").exists())
        self.assertFalse((_common.ROOT / "engine/include/mosaic/world").exists())


class CommentTests(unittest.TestCase):
    def test_finds_markers_in_comments_only(self):
        source = (
            "/// Doc comment.\n"
            "// TODO: later\n"
            "// TODO(#12): tracked\n"
            'auto a = "// TODO"; int n = 1\'000\'000;\n'
            'auto raw = R"x(/* FIXME */)x"; char q = \'"\';\n'
            "/* fine\n   added in Wave 3 by ChatGPT */\n"
            "int todo = 0; /* AI agents wave hands */\n"
        )
        found = check_comments.find_banned_comments(source)
        self.assertEqual(
            [(line, marker) for line, _, marker in found],
            [(2, "TODO"), (7, "ChatGPT"), (7, "Wave 3")],
        )


class TreeHygieneTests(unittest.TestCase):
    def test_source_chosen_by_a_variable_counts_as_listed(self):
        listed = {"sdl3/surface_*.cpp", "*", "input.cpp"}
        self.assertTrue(check_tree_hygiene.is_listed("sdl3/surface_null.cpp", listed))
        self.assertFalse(check_tree_hygiene.is_listed("sdl3/window.cpp", listed))

    def test_detects_empty_dirs_stray_artifacts_redundant_gitkeep_orphaned_shaders_and_unregistered_sources(
        self,
    ):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "CMakePresets.json").write_text("{}", encoding="utf-8")
            (root / "CMakeLists.txt").write_text("", encoding="utf-8")
            (root / "a.txt").write_text("diff", encoding="utf-8")
            (root / "crashes").mkdir()
            (root / "mosaic_tps_trace.json").write_text("{}", encoding="utf-8")
            (root / "crash.log").write_text("err", encoding="utf-8")
            (root / "out/logs").mkdir(parents=True)
            (root / "Vendor/cache").mkdir(parents=True)
            (root / "docs/empty_dir").mkdir(parents=True)
            (root / "examples/demo").mkdir(parents=True)
            (root / "examples/demo/.gitkeep").write_text("", encoding="utf-8")
            (root / "examples/demo/asset.wav").write_text("x", encoding="utf-8")
            (root / "examples/app/src").mkdir(parents=True)
            (root / "examples/app/CMakeLists.txt").write_text(
                "add_executable(app src/main.cpp not_orphan.cpp) # orphan.cpp\n", encoding="utf-8"
            )
            (root / "examples/app/src/main.cpp").write_text(
                "int main(){}\n", encoding="utf-8"
            )
            (root / "examples/app/src/orphan.cpp").write_text(
                "int helper(){}\n", encoding="utf-8"
            )
            (root / "engine/src/core").mkdir(parents=True)
            (root / "engine/src/core/CMakeLists.txt").write_text(
                "active.cpp\nsub/orphan.cpp old_orphan.cpp\n", encoding="utf-8"
            )
            (root / "engine/src/core/stray.log").write_text("log", encoding="utf-8")
            (root / "engine/src/core/active.cpp").write_text(
                "void g(){}\n", encoding="utf-8"
            )
            (root / "engine/src/core/orphan.cpp").write_text(
                "void f(){}\n", encoding="utf-8"
            )
            (root / "engine/src/audio").mkdir(parents=True)
            (root / "engine/src/audio/CMakeLists.txt").write_text("", encoding="utf-8")
            (root / "engine/src/audio/miniaudio_impl.cpp").write_text("", encoding="utf-8")
            (root / "tests").mkdir(parents=True)
            (root / "tests/CMakeLists.txt").write_text(
                "test_ok.cpp\n${CMAKE_CURRENT_SOURCE_DIR}/core/test_nested_ok.cpp\nold/test_orphan.cpp\n", encoding="utf-8"
            )
            (root / "tests/test_ok.cpp").write_text("", encoding="utf-8")
            (root / "tests/test_orphan.cpp").write_text("", encoding="utf-8")
            (root / "tests/core").mkdir(parents=True)
            (root / "tests/core/test_nested_ok.cpp").write_text("", encoding="utf-8")
            (root / "tests/core/test_nested_orphan.cpp").write_text("", encoding="utf-8")
            (root / "templates/starter").mkdir(parents=True)
            (root / "templates/starter/CMakeLists.txt").write_text("", encoding="utf-8")
            (root / "templates/starter/CMakeCache.txt").write_text("", encoding="utf-8")
            (root / "cmake").mkdir()
            (root / "cmake/SlangShaders.cmake").write_text(
                "foreach(_prog IN ITEMS used) # unused\n", encoding="utf-8"
            )
            shaders = root / "engine/assets/shaders_slang"
            shaders.mkdir(parents=True)
            (shaders / "used.slang").write_text('#include "shared.slang"\n', encoding="utf-8")
            (shaders / "shared.slang").write_text("", encoding="utf-8")
            (shaders / "unused.slang").write_text("", encoding="utf-8")

            errors = check_tree_hygiene.check_trees(root)
            joined = "\n".join(errors)
            self.assertNotIn("CMakePresets.json", joined)
            self.assertNotIn("CMakeLists.txt: stray TXT", joined)
            self.assertIn("a.txt: stray TXT artifact in repository root", joined)
            self.assertIn("crashes/: unexpected directory in repository root", joined)
            self.assertIn(
                "mosaic_tps_trace.json: stray JSON/trace artifact in repository root",
                joined,
            )
            self.assertIn(
                "crash.log: forbidden generated/stray artifact in repository root",
                joined,
            )
            self.assertIn("Vendor/: unexpected directory in repository root", joined)
            self.assertIn("out/: may only contain worktrees/", joined)
            self.assertIn("docs/empty_dir: empty directory", joined)
            self.assertIn("examples/demo/.gitkeep: redundant placeholder", joined)
            self.assertIn(
                "examples/app/src/orphan.cpp: unregistered source missing from examples/app/CMakeLists.txt",
                joined,
            )
            self.assertNotIn("examples/app/src/main.cpp", joined)
            self.assertIn(
                "engine/src/core/stray.log: forbidden generated/stray artifact", joined
            )
            self.assertIn("engine/src/core/orphan.cpp: unregistered source", joined)
            self.assertNotIn("miniaudio_impl.cpp", joined)
            self.assertIn("tests/test_orphan.cpp: unregistered test", joined)
            self.assertNotIn("test_ok.cpp", joined)
            self.assertIn("tests/core/test_nested_orphan.cpp: unregistered test", joined)
            self.assertNotIn("test_nested_ok.cpp", joined)
            self.assertNotIn("templates/: unexpected directory", joined)
            self.assertNotIn("templates/starter/CMakeLists.txt", joined)
            self.assertIn(
                "templates/starter/CMakeCache.txt: forbidden generated/stray artifact",
                joined,
            )
            self.assertIn("shaders_slang/unused.slang: not registered", joined)
            self.assertNotIn("shaders_slang/used.slang", joined)
            self.assertNotIn("shaders_slang/shared.slang", joined)

    def test_allows_worktrees_in_out(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "out/worktrees/session-1").mkdir(parents=True)
            self.assertEqual(check_tree_hygiene.check_root(root), [])

    def test_enforces_sloc_ceiling_excluding_comments_and_vendor(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            mod = root / "engine/src/core"
            mod.mkdir(parents=True)
            (mod / "CMakeLists.txt").write_text("a.cpp\n", encoding="utf-8")
            (mod / "a.cpp").write_text(
                "/* two\n   lines */\n\n// note\nint a = 1; // note\n" * 10, encoding="utf-8"
            )
            vendor = root / "engine/vendor/thirdparty"
            vendor.mkdir(parents=True)
            (vendor / "big.hpp").write_text("// vendor\n" * 500, encoding="utf-8")

            total, files = check_tree_hygiene.count_first_party_sloc(root)
            self.assertEqual(total, 10)
            self.assertEqual(files, 1)
            self.assertEqual(check_tree_hygiene.check_trees(root, sloc_ceiling=10), [])
            errors = check_tree_hygiene.check_trees(root, sloc_ceiling=9)
            self.assertTrue(any("SLOC ceiling exceeded" in err for err in errors))


class HeaderFirewallListTests(unittest.TestCase):
    def test_firewall_covers_actual_installed_source_headers(self):
        root = check_header_firewall.INCLUDE_DIR
        expected = {
            p.relative_to(root).as_posix()
            for p in (root / "mosaic").rglob("*")
            if p.suffix in {".h", ".hpp", ".hxx"}
        }
        self.assertGreater(len(expected), 150)
        expected.add("mosaic/base/version.hpp")
        self.assertEqual(expected, set(check_header_firewall.PUBLIC_SDK_HEADERS))

    def test_header_templates_are_rendered_from_the_version_file(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            include = root / "include"
            (include / "mosaic/base").mkdir(parents=True)
            (include / "mosaic/base/version.hpp.in").write_text(
                "#define A @PROJECT_VERSION_MAJOR@.@PROJECT_VERSION_MINOR@.@PROJECT_VERSION_PATCH@\n"
                '#define B "@PROJECT_VERSION@"\n',
                encoding="utf-8",
            )
            (root / "VERSION").write_text("3.14.1\n", encoding="utf-8")
            with patch.multiple(
                check_header_firewall,
                INCLUDE_DIR=include,
                VERSION_FILE=root / "VERSION",
                HEADER_TEMPLATES=("mosaic/base/version.hpp.in",),
            ):
                check_header_firewall.render_templates(root / "out")
                (include / "mosaic/base/version.hpp.in").write_text("@OTHER@\n", encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "no value for OTHER"):
                    check_header_firewall.render_templates(root / "out")
            self.assertEqual(
                (root / "out/mosaic/base/version.hpp").read_text(encoding="utf-8"),
                '#define A 3.14.1\n#define B "3.14.1"\n',
            )


class CheckDocsTests(unittest.TestCase):
    def test_scans_docs_tree_validates_headers_and_presets(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "engine/include/mosaic/app").mkdir(parents=True)
            (root / "engine/include/mosaic/app/app.hpp").write_text("#pragma once\n", encoding="utf-8")
            (root / "engine/include/mosaic/base").mkdir(parents=True)
            (root / "engine/include/mosaic/base/version.hpp.in").write_text("", encoding="utf-8")
            (root / "CMakePresets.json").write_text(
                '{"configurePresets":[{"name":"win-mingw-debug"}]}', encoding="utf-8"
            )
            (root / ".github").mkdir(parents=True)
            (root / "examples").mkdir(parents=True)
            (root / "scripts").mkdir(parents=True)
            (root / "tools").mkdir(parents=True)
            (root / "editor/docs").mkdir(parents=True)
            (root / "editor/CMakePresets.json").write_text(
                '{"configurePresets":[{"name":"linux-gcc14-release"}]}', encoding="utf-8"
            )
            (root / "editor/docs/guide.md").write_text(
                "# The *Guide*, part 1\n\n`linux-gcc14-release` `linux-gcc14-ghost`\n"
                "[ok](#the-guide-part-1) [bad](#part-2) [gone](gone.md)\n",
                encoding="utf-8",
            )
            (root / "docs/reference").mkdir(parents=True)
            for name in (
                "README.md",
                "AGENTS.md",
                "CONTRIBUTING.md",
                "CHANGELOG.md",
                ".github/SECURITY.md",
                ".github/SUPPORT.md",
                ".github/CODE_OF_CONDUCT.md",
                ".github/PULL_REQUEST_TEMPLATE.md",
                "editor/README.md",
                "examples/README.md",
                "tools/README.md",
                "scripts/README.md",
                "docs/README.md",
                "docs/MANIFESTO.md",
                "docs/ARCHITECTURE.md",
            ):
                (root / name).write_text("# Doc\n", encoding="utf-8")
            (root / "docs/reference/ci-baselines.md").write_text("# Doc\n", encoding="utf-8")
            (root / "docs/bad.md").write_text(
                "Use `win-mingw-ghost`.\n\n```cpp\n#include <mosaic/app/app.hpp>\n"
                "#include <mosaic/graphics/world_renderer.hpp>\n"
                "#include <mosaic/base/version.hpp>\n```\n",
                encoding="utf-8",
            )

            errors, count = check_docs.check_docs(root)
            joined = "\n".join(errors)
            self.assertGreaterEqual(count, 10)
            self.assertIn("non-existent header in code block -> <mosaic/graphics/world_renderer.hpp>", joined)
            self.assertNotIn("app/app.hpp", joined)
            self.assertNotIn("base/version.hpp", joined)
            self.assertIn("unknown CMake preset -> `win-mingw-ghost`", joined)
            editor_doc = [error for error in errors if error.startswith("editor/docs/guide.md")]
            self.assertEqual(
                editor_doc,
                [
                    "editor/docs/guide.md: no such heading -> #part-2",
                    "editor/docs/guide.md: broken link -> gone.md",
                    "editor/docs/guide.md: unknown CMake preset -> `linux-gcc14-ghost`",
                ],
            )


class DocExcerptTests(unittest.TestCase):
    SOURCE = "int main() {\n  if (ready) {\n    Run();\n  }\n}\n"

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        (self.root / "examples/demo").mkdir(parents=True)
        (self.root / "examples/demo/main.cpp").write_text(self.SOURCE, encoding="utf-8")
        (self.root / "secret.cpp").write_text(self.SOURCE, encoding="utf-8")

    def check(self, markdown):
        return check_docs.check_excerpts(self.root, "doc.md", markdown)

    def block(self, body, source="examples/demo/main.cpp"):
        return f"<!-- excerpt: {source} -->\n\n```cpp\n{body}```\n"

    def test_contiguous_lines_match_at_any_indentation(self):
        self.assertEqual(self.check(self.block(self.SOURCE)), [])
        self.assertEqual(self.check(self.block("if (ready) {\n  Run();   \n}\n")), [])

    def test_drifted_reordered_or_elided_code_fails(self):
        for body in ("Stop();\n", "if (ready) {\n  Run();\nint main() {\n", "int main() {\n    Run();\n"):
            errors = self.check(self.block(body))
            self.assertEqual(len(errors), 1, body)
            self.assertIn("does not match examples/demo/main.cpp", errors[0])

    def test_relative_indentation_is_significant(self):
        self.assertEqual(len(self.check(self.block("if (ready) {\nRun();\n}\n"))), 1)

    def test_bad_sources_and_empty_blocks_fail(self):
        self.assertIn("does not exist", self.check(self.block("x\n", "examples/demo/gone.cpp"))[0])
        self.assertIn("under examples/", self.check(self.block(self.SOURCE, "secret.cpp"))[0])
        self.assertIn(
            "under examples/", self.check(self.block(self.SOURCE, "examples/../secret.cpp"))[0]
        )
        self.assertIn("empty excerpt", self.check(self.block(""))[0])

    def test_marker_must_be_followed_by_a_closed_block(self):
        marker = "<!-- excerpt: examples/demo/main.cpp -->\n"
        for text in (marker, marker + "prose\n```cpp\nStop();\n```\n", marker + "```cpp\nStop();\n"):
            errors = self.check(text)
            self.assertEqual(len(errors), 1, text)
            self.assertIn("not followed by", errors[0])

    def test_markers_inside_code_blocks_are_ignored(self):
        self.assertEqual(
            self.check("```markdown\n<!-- excerpt: examples/demo/gone.cpp -->\n```\n"), []
        )


if __name__ == "__main__":
    unittest.main()
