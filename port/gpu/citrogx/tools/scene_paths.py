"""Build compact shader variants. Keep the full program for other draw states."""

import sys
from difflib import SequenceMatcher
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pica_shader_paths as pica

# Bits 0..15 follow scene.v.pica and Painter::switches. Bits 16..18 select
# enabled texture units. Unlisted combinations use the full shader.
# Group common draw states by the low 16 bits.
FAMILIES = (
    (0x74351, 0x74B51),
    (0x71B59, 0x77359, 0x75359, 0x71B51, 0x77351, 0x75351, 0x71B71, 0x77371, 0x75371, 0x75279, 0x71A59),
    (0x10100, 0x00000),
    (0x30311, 0x30851, 0x30840),
)
CAPACITY = 512


def selected(code, start, end, mask):
    pc = start
    while pc < end:
        word = code[pc]
        op = word >> 26
        if op == pica.IFU:
            alternate, size = (word >> 10) & 0xFFF, word & 255
            if not pc < alternate <= alternate + size <= end:
                raise ValueError("unexpected IFU limits")
            if mask >> (word >> 22 & 15) & 1:
                yield from selected(code, pc + 1, alternate, mask)
            else:
                yield from selected(code, alternate, alternate + size, mask)
            pc = alternate + size
        elif op == pica.NOP:
            pc += 1
        elif op == pica.END:
            yield word
            return
        elif 0x20 <= op < 0x30:
            raise ValueError(f"unsupported control instruction at {pc}")
        else:
            yield word
            pc += 1


def compact(path, descs, units):
    """Remove unused coordinate calculations. Treat partial register writes conservatively."""
    if path[-1] >> 26 != pica.END:
        raise ValueError("missing final END")
    # Initialize unused outputs with the same full-width MOV used to initialize r0.
    initial = path[0]
    if (
        initial >> 26 != 0x13
        or initial >> 21 & 31 != 16
        or initial >> 12 & 127 < 32
        or descs[initial & 127] & 15 != 15
    ):
        raise ValueError("expected the scene shader to start with a constant MOV")
    live = [0] * 32
    kept = [path[-1]]
    for word in reversed(path[:-1]):
        op = word >> 26
        if op == pica.MOVA:
            kept.append(word)
            continue
        if op >= 0x38:  # MAD
            dest = word >> 24 & 31
            desc = descs[word & 31]
            src = [word >> 17 & 31, word >> 10 & 127, word >> 5 & 31]
        elif op in (0, 1, 2, 8, 12, 13, 14, 15, 19):  # ADD, DP3, DP4, MUL, MAX, MIN, RCP, RSQ, MOV
            dest = word >> 21 & 31
            desc = descs[word & 127]
            src = [word >> 12 & 127]
            if op < 14:
                src.append(word >> 7 & 31)
        else:
            raise ValueError(f"Unsupported instruction {op:#x}")
        if 2 <= dest <= 4 and not (units & (1 << (dest - 2))):
            if op != 19 or desc & 15 != 15:
                raise ValueError("expected one full MOV per output")
            kept.append(initial & ~(31 << 21) | dest << 21)
            continue
        needed = desc & 15
        if dest >= 16:
            needed &= live[dest]
            if not needed:
                continue
            live[dest] &= ~needed
        kept.append(word)
        # Dot products always consume every component. RCP and RSQ are scalar.
        lanes = {1: 14, 2: 15, 14: 8, 15: 8}.get(op, needed)
        for reg, shift in zip(src, (5, 14, 23)):
            if 16 <= reg < 32:
                for lane in range(4):
                    if lanes & (8 >> lane):
                        live[reg] |= 8 >> ((desc >> (shift + 6 - 2 * lane)) & 3)
    if any(live):
        raise ValueError("read of an uninitialized temporary")
    return kept[::-1]


def generate(shader, output):
    code, descs, programs = pica.load(shader)
    if len(programs) != 2:
        raise ValueError("Expected one scene program and one batch program")
    for program in programs:
        explorer = pica.Explorer(code, descs, program)
        explorer.run()
        if explorer.findings:
            raise ValueError(sorted(explorer.findings))
    scene = programs[0]
    if scene["outputs"] != [0, 1, 2, 3, 4]:
        raise ValueError("Expected position, color and three texture outputs")
    combined = list(code)
    cases = []

    def merge(paths, start):
        # Keep shared arithmetic in line. In particular, the normal matrix,
        # fog and texture coordinate choices are independent: factoring only
        # a common prefix/suffix would repeat the entire lighting calculation.
        variants = list(dict.fromkeys(paths.values()))
        if len(variants) == 1:
            return list(variants[0])
        shared = variants[0]
        for other in variants[1:]:
            spans = SequenceMatcher(None, shared, other, autojunk=False).get_matching_blocks()
            shared = tuple(w for i, _, n in spans for w in shared[i : i + n])
        if shared:
            out = []
            cursor = dict.fromkeys(paths, 0)
            for word in shared:
                gap = {}
                for key, path in paths.items():
                    i = cursor[key]
                    j = path.index(word, i)
                    gap[key] = path[i:j]
                    cursor[key] = j + 1
                out.extend(merge(gap, start + len(out)))
                out.append(word)
            out.extend(merge({k: path[cursor[k] :] for k, path in paths.items()}, start + len(out)))
            return out

        # Select a uniform that separates as many distinct alternatives as
        # possible. No new uniforms, subroutine calls or dynamic uploads.
        splits = []
        for bit in range(16):
            yes = {k: v for k, v in paths.items() if k & (1 << bit)}
            no = {k: v for k, v in paths.items() if k not in yes}
            if yes and no:
                score = len(set(yes.values())) + len(set(no.values()))
                splits.append((score, abs(len(yes) - len(no)), bit, yes, no))
        if not splits:
            raise ValueError("texture unit count requires a separate shader family")
        _, _, bit, yes, no = min(splits)

        def arm(group, at):
            words = merge(group, at)
            # Two nested IFUs cannot end on the same instruction.
            if not words or any(w >> 26 == pica.IFU for w in words):
                words.append(pica.NOP << 26)
            return words

        left = arm(yes, start + 1)
        alternate = start + 1 + len(left)
        right = arm(no, alternate)
        if len(right) > 255:
            raise ValueError("ELSE too large")
        return [pica.IFU << 26 | bit << 22 | alternate << 10 | len(right)] + left + right

    for family in FAMILIES:
        start = len(combined)
        leaves = {}
        for mask in family:
            path = list(selected(code, scene["entry"], scene["end"], mask))
            leaves[mask] = tuple(compact(path, descs, mask >> 16))
        combined.extend(merge(leaves, start))
        program = dict(scene, entry=start, end=len(combined))
        explorer = pica.Explorer(combined, descs, program)
        explorer.run()
        if explorer.findings:
            raise ValueError(f"{family}: invalid program: {explorer.findings}")
        for mask, path in leaves.items():
            if tuple(selected(combined, start, len(combined), mask)) != path:
                raise ValueError(f"{mask:#x}: changed vertex instructions")
            cases.append(
                f"    case 0x{mask:04x}: return 0x7fff0000u | {start}; // {len(path)} arithmetic and output words"
            )
    if len(combined) > CAPACITY:
        raise ValueError(f"vertex program uses {len(combined)} words, exceeds {CAPACITY} instructions")
    lines = [
        "// Generated by tools/scene_paths.py",
        "#ifdef __cplusplus",
        "inline u32 sceneEntry(u32 flags, u32 units, u32 fallback) {",
        "    switch (flags | ((units & 7u) << 16)) {",
        *cases,
        "    default: return fallback;",
        "    }",
        "}",
        "#else",
        f"enum {{ originalWords = {len(code)} }};",
        "static u32 vertexCode[] = {",
    ]
    for i in range(0, len(combined), 6):
        lines.append("    " + ", ".join(f"0x{w:08x}" for w in combined[i : i + 6]) + ",")
    lines.extend(["};", "#endif"])
    Path(output).write_text("\n".join(lines) + "\n")


def pack(directory):
    shader = directory / "programs.shbin"
    generate(shader, directory / "scene_paths.inc")
    data = shader.read_bytes()
    lines = ["alignas(4) extern const unsigned char citrogxVertexPrograms[] = {"]
    for start in range(0, len(data), 16):
        lines.append("    " + ", ".join(map(str, data[start : start + 16])) + ",")
    lines.extend(
        ["};", "extern const unsigned int citrogxVertexPrograms_size = sizeof(citrogxVertexPrograms);"]
    )
    (directory / "programs.cpp").write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    pack(Path(sys.argv[1]))
