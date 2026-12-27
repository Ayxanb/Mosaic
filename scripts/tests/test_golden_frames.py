import struct
import sys
import tempfile
import unittest
import zlib
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import compare_images
import golden_frames


def write_png(path: Path, width: int, height: int, pixels: bytes, method: int = 0) -> None:
    """RGB PNG with every row stored under the given filter."""
    stride = width * 3
    rows = bytearray()
    above = bytes(stride)
    for y in range(height):
        row = pixels[y * stride : (y + 1) * stride]
        rows.append(method)
        for i, value in enumerate(row):
            left = row[i - 3] if i >= 3 else 0
            corner = above[i - 3] if i >= 3 else 0
            predicted = (
                0,
                left,
                above[i],
                (left + above[i]) // 2,
                compare_images._paeth(left, above[i], corner),
            )[method]
            rows.append((value - predicted) & 255)
        above = row

    def chunk(kind: bytes, data: bytes) -> bytes:
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(bytes(rows)))
        + chunk(b"IEND", b"")
    )


class CompareImagesTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.dir = Path(self.temp.name)
        self.addCleanup(self.temp.cleanup)
        self.pixels = bytes((i * 37) % 251 for i in range(10 * 10 * 3))
        write_png(self.dir / "a.png", 10, 10, self.pixels)

    def other(self, pixels: bytes, width: int = 10, height: int = 10, method: int = 0):
        write_png(self.dir / "b.png", width, height, pixels, method)
        return compare_images.compare(self.dir / "a.png", self.dir / "b.png")

    def test_every_row_filter_decodes(self):
        for method in range(5):
            write_png(self.dir / "f.png", 10, 10, self.pixels, method)
            self.assertEqual(compare_images.read_png(self.dir / "f.png").pixels, self.pixels)

    def test_small_differences_pass(self):
        self.assertIsNone(self.other(bytes(min(value + 8, 255) for value in self.pixels)))

    def test_one_pixel_in_a_hundred_fails_with_its_position(self):
        changed = bytearray(self.pixels)
        changed[(3 * 10 + 4) * 3] ^= 128
        message = self.other(bytes(changed))
        self.assertIn("1 pixels (1.00%)", message)
        self.assertIn("x=4 y=3", message)

    def test_size_mismatch_and_missing_file_fail(self):
        self.assertIn("5x10", self.other(self.pixels[: 5 * 10 * 3], width=5))
        self.assertIn(
            "missing image", compare_images.compare(self.dir / "a.png", self.dir / "no.png")
        )


class GoldenFramesTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.output = Path(temp.name) / "out"
        self.references = Path(temp.name) / "refs"
        self.output.mkdir()

    def check(self, update: bool = False, *, strict: bool = False) -> int:
        with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            return golden_frames.check(self.output, self.references, update, strict=strict)

    def render(self):
        for scene in golden_frames.SCENES:
            write_png(self.output / f"{scene}.png", 2, 2, bytes(12))

    def test_no_output_and_no_reference_never_pass(self):
        self.assertEqual(self.check(), 1)
        self.render()
        self.assertEqual(self.check(), 1)

    def test_update_then_match(self):
        self.render()
        self.assertEqual(self.check(update=True), 0)
        self.assertEqual(self.check(), 0)

    def test_software_renderers_have_their_own_references(self):
        line = "[INFO] [Rhi] GPU '{}' ({}, vendor 0x10005, device 0x0000, driver 0x1)"
        lavapipe = golden_frames.renderer_of(line.format("llvmpipe (LLVM 19, 256 bits)", "cpu"))
        self.assertEqual(lavapipe, "lavapipe")
        self.assertEqual(golden_frames.renderer_of(line.format("SwiftShader", "cpu")), "cpu")
        gpu = golden_frames.renderer_of(line.format("Intel(R) Iris(R) Xe Graphics", "integrated"))
        self.assertEqual(golden_frames.references_for(gpu), golden_frames.REFERENCES)
        self.assertEqual(
            golden_frames.references_for(lavapipe), golden_frames.REFERENCES / "lavapipe"
        )
        self.assertIsNone(golden_frames.renderer_of("no device line"))

    def test_skip_marker(self):
        (self.output / golden_frames.SKIP_MARKER).write_text("no device", encoding="utf-8")
        self.assertEqual(self.check(), golden_frames.SKIP_CODE)
        self.assertEqual(self.check(strict=True), 1)


if __name__ == "__main__":
    unittest.main()
