import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import pica_shader_paths as pica
import scene_paths as scene

END = pica.END << 26
NOP = pica.NOP << 26
MOVA = pica.MOVA << 26
# Use the xyzw swizzle with full, xyz and w write masks.
DESCRIPTORS = [(0x1B << 5) | mask for mask in (15, 14, 1)]


def mov(dest, src, descriptor=0):
    return (0x13 << 26) | (dest << 21) | (src << 12) | descriptor


def ifu(bit, alternate, size):
    return (pica.IFU << 26) | (bit << 22) | (alternate << 10) | size


INIT = mov(16, 32)
SCENE = [INIT, ifu(11, 3, 1), mov(0, 0), mov(0, 1), mov(1, 4), mov(2, 16), mov(3, 2), mov(4, 3), END]


def program(entry, end, outputs):
    header = bytearray(0x40)
    struct.pack_into("<4s4xII", header, 0, b"DVLE", entry, end)
    struct.pack_into("<II", header, 0x28, len(header), len(outputs))
    return header + b"".join(struct.pack("<4H", 0, reg, 15, 0) for reg in outputs)


def shader_binary(vertex, batch):
    code = vertex + batch
    words = struct.pack(f"<{len(code)}I", *code)
    descs = b"".join(struct.pack("<I4x", desc) for desc in DESCRIPTORS)
    header = bytearray(0x28)
    struct.pack_into(
        "<4s4x4I",
        header,
        0,
        b"DVLP",
        len(header),
        len(code),
        len(header) + len(words),
        len(DESCRIPTORS),
    )
    shared = header + words + descs
    first = program(0, len(vertex), range(5))
    second = program(len(vertex), len(code), [0])
    offset = 16 + len(shared)
    return struct.pack("<4s3I", b"DVLB", 2, offset, offset + len(first)) + shared + first + second


class ShaderPaths(unittest.TestCase):
    def test_nested_branches_select_only_the_active_moves(self):
        a, b, c = mov(0, 1), mov(0, 2), mov(0, 3)
        code = [ifu(0, 5, 1), ifu(2, 3, 1), a, b, NOP, c, END]
        for mask, expected in [(0, c), (4, c), (1, b), (5, a)]:
            with self.subTest(mask=mask):
                self.assertEqual(list(scene.selected(code, 0, len(code), mask)), [expected, END])

    def test_rejects_branches_outside_their_block(self):
        for code in (
            [ifu(0, 0, 1), END],
            [ifu(0, 2, 1), END],
            [ifu(0, 3, 1), ifu(1, 3, 1), NOP, NOP, END],
        ):
            with self.subTest(code=code), self.assertRaisesRegex(ValueError, "IFU limits"):
                list(scene.selected(code, 0, len(code), 1))

    def test_rejects_unsupported_control_flow(self):
        for op in (pica.CALL, pica.LOOP, pica.JMPC):
            with self.subTest(op=op), self.assertRaisesRegex(ValueError, "unsupported control"):
                list(scene.selected([op << 26, END], 0, 2, 0))

    def test_disabled_unit_drops_only_its_dependencies(self):
        path = [INIT, mov(17, 1), mov(18, 2), mov(2, 17), mov(3, 18), END]
        self.assertEqual(scene.compact(path, DESCRIPTORS, 2), [mov(18, 2), mov(2, 32), mov(3, 18), END])

    def test_partial_writes_must_define_all_live_components(self):
        path = [INIT, mov(17, 1, 1), mov(17, 2, 2), mov(0, 17), END]
        self.assertEqual(scene.compact(path, DESCRIPTORS, 0), path[1:])
        del path[2]
        with self.assertRaisesRegex(ValueError, "uninitialized temporary"):
            scene.compact(path, DESCRIPTORS, 0)

    def test_rejects_invalid_compaction_inputs(self):
        for path, reason in [
            ([INIT, mov(0, 0)], "missing final END"),
            ([mov(16, 0), END], "constant MOV"),
            ([INIT, mov(2, 0, 1), END], "full MOV per output"),
            ([INIT, 0x11 << 26, END], "Unsupported instruction"),
        ]:
            with self.subTest(reason=reason), self.assertRaisesRegex(ValueError, reason):
                scene.compact(path, DESCRIPTORS, 0)


class ShaderPacking(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.directory = Path(folder.name)
        self.shader = self.directory / "programs.shbin"
        self.paths = self.directory / "scene_paths.inc"
        self.source = self.directory / "programs.cpp"

    def test_pack_preserves_binary_and_selects_each_scene_path(self):
        batch = [mov(0, 0), END]
        data = shader_binary(SCENE, batch)
        self.shader.write_bytes(data)
        scene.pack(self.directory)
        initializer = self.source.read_text().split("{", 1)[1].split("}", 1)[0]
        self.assertEqual(bytes(map(int, re.findall(r"\d+", initializer))), data)
        paths = self.paths.read_text()
        cases = {
            int(key, 16): int(entry)
            for key, entry in re.findall(r"case (0x[0-9a-f]+): return 0x7fff0000u \| (\d+);", paths)
        }
        self.assertEqual(set(cases), {mask for family in scene.FAMILIES for mask in family})
        self.assertIn("default: return fallback;", paths)
        code = [int(word, 16) for word in re.findall(r"0x[0-9a-f]{8}", paths.split("#else")[1])]
        self.assertEqual(code[: len(SCENE + batch)], SCENE + batch)
        for mask, entry in cases.items():
            with self.subTest(mask=hex(mask)):
                self.assertGreaterEqual(entry, len(SCENE + batch))
                units = mask >> 16
                expected = [INIT] if units & 1 else []
                expected.extend([mov(0, 0 if mask & (1 << 11) else 1), mov(1, 4)])
                for unit, source in enumerate((16, 2, 3)):
                    expected.append(mov(2 + unit, source if units & (1 << unit) else 32))
                self.assertEqual(list(scene.selected(code, entry, len(code), mask)), expected + [END])

    def reject(self, data, reason):
        self.shader.write_bytes(data)
        with self.assertRaisesRegex(ValueError, reason):
            scene.pack(self.directory)
        self.assertFalse(self.paths.exists())
        self.assertFalse(self.source.exists())

    def test_rejects_missing_binary_blocks(self):
        data = shader_binary(SCENE, [mov(0, 0), END])
        for tag in (b"DVLB", b"DVLP", b"DVLE"):
            with self.subTest(tag=tag):
                self.reject(data.replace(tag, b"FAIL", 1), tag.decode())

    def test_rejects_missing_component_on_one_scene_path(self):
        vertex = SCENE.copy()
        vertex[3] = mov(0, 1, 1)
        self.reject(shader_binary(vertex, [mov(0, 0), END]), r"o0 not written in \.w")

    def test_rejects_repeated_batch_output(self):
        self.reject(
            shader_binary(SCENE, [mov(0, 0), mov(0, 1, 2), END]), r"o0 written more than once in \.w"
        )

    def test_rejects_unsafe_batch_control_flow(self):
        end = len(SCENE) + 3
        for prefix, reason in [
            ([MOVA, MOVA], "two MOVA"),
            ([pica.BREAK << 26], "break outside a loop"),
            ([ifu(0, end, 0), ifu(1, end, 0), NOP], "two blocks end"),
        ]:
            with self.subTest(reason=reason):
                self.reject(shader_binary(SCENE, prefix + [mov(0, 0), END]), reason)

    def test_rejects_missing_batch_end(self):
        self.reject(shader_binary(SCENE, [mov(0, 0)]), "runs past the code")

    def test_rejects_program_larger_than_instruction_memory(self):
        batch = [NOP] * (scene.CAPACITY - len(SCENE) - 2) + [mov(0, 0), END]
        self.reject(shader_binary(SCENE, batch), "exceeds .* instructions")


if __name__ == "__main__":
    unittest.main(verbosity=2)
