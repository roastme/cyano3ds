"""Check PICA control flow and output writes for the assembled vertex programs."""

import struct
from pathlib import Path

LIMITS = {"call": 4, "if": 8, "loop": 4}
END, NOP, BREAK, BREAKC = 0x22, 0x21, 0x20, 0x23
CALL, CALLC, CALLU, IFU, IFC, LOOP, JMPC, JMPU = 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2C, 0x2D
MOVA = 0x12
COMPONENTS = "xyzw"


def load(path):
    data = Path(path).read_bytes()
    if data[:4] != b"DVLB":
        raise ValueError("not a DVLB file")
    count = struct.unpack_from("<I", data, 4)[0]
    offsets = struct.unpack_from("<%dI" % count, data, 8)
    dvlp = 8 + 4 * count
    if data[dvlp : dvlp + 4] != b"DVLP":
        raise ValueError("DVLP block missing")
    code_offset, code_words, desc_offset, desc_count = struct.unpack_from("<IIII", data, dvlp + 8)
    code = struct.unpack_from("<%dI" % code_words, data, dvlp + code_offset)
    descs = [struct.unpack_from("<I", data, dvlp + desc_offset + 8 * i)[0] for i in range(desc_count)]
    programs = []
    for offset in offsets:
        if data[offset : offset + 4] != b"DVLE":
            raise ValueError("DVLE block missing")
        entry, end = struct.unpack_from("<II", data, offset + 8)
        const_offset, const_count = struct.unpack_from("<II", data, offset + 0x18)
        out_offset, out_count = struct.unpack_from("<II", data, offset + 0x28)
        bools, ints = {}, {}
        for i in range(const_count):
            at = offset + const_offset + 20 * i
            kind, register = struct.unpack_from("<HH", data, at)
            if kind == 0:
                bools[register] = data[at + 4] & 1
            elif kind == 1:
                ints[register] = tuple(data[at + 4 : at + 8])
        outputs = sorted(
            {
                struct.unpack_from("<HHHH", data, offset + out_offset + 8 * i)[1]
                for i in range(out_count)
            }
        )
        programs.append({"entry": entry, "end": end, "outputs": outputs, "bools": bools, "ints": ints})
    return code, descs, programs


def destination(word, descs):
    """Output register and component mask an instruction writes, or None."""
    op = word >> 26
    if op >= 0x30:
        dest, desc = word >> 24 & 0x1F, descs[word & 0x1F]
    elif op <= 0x0F or op == 0x13 or 0x18 <= op <= 0x1B:
        dest, desc = word >> 21 & 0x1F, descs[word & 0x7F]
    else:
        return None
    return (dest, desc & 0xF) if dest < 0x10 else None


class Explorer:
    """Walks every path of one program. Stack entries: (kind, final, back, count, increment, start)
    with kind 'if', 'call' or 'loop'; `final` is the address after the block's last instruction."""

    def __init__(self, code, descs, program, bools=None, int_uniforms=None, memo=None):
        self.code, self.descs, self.program = code, descs, program
        self.bools = bools  # None: every ifu/callu both ways
        self.ints = int_uniforms  # None: every loop once or twice
        if bools is not None:
            for register, value in program["bools"].items():
                self.bools = self.bools | 1 << register if value else self.bools & ~(1 << register)
        if int_uniforms is not None:
            self.ints = list(int_uniforms)
            for register, value in program["ints"].items():
                self.ints[register] = value
        self.findings = set()
        self.depth = {"call": 0, "if": 0, "loop": 0}
        # State -> loop registers read from there to the end -> their values ->
        # (instructions, findings). Runs of one program with the same bools and other
        # loop counts may share one memo; `depth` then counts new states only.
        self.memo = {} if memo is None else memo
        self.read = set()
        self.tested = 0  # bool registers looked at, a bit each

    def note(self, text):
        self.findings.add(text)

    def bool_choices(self, word):
        index = word >> 22 & 0xF
        self.tested |= 1 << index
        if self.bools is None:
            return (False, True)
        return (bool(self.bools >> index & 1),)

    def leave_blocks(self, pc, stack):
        """The unit's check after an instruction: the block whose final address is pc ends."""
        handled = 0
        while stack and stack[-1][1] == pc:
            kind, final, back, count, increment, start = stack[-1]
            handled += 1
            if handled == 2:
                self.note(
                    "two blocks end on the same instruction (address %d): the unit leaves one per instruction"
                    % pc
                )
            if kind == "loop" and count > 0:
                stack = stack[:-1] + ((kind, final, back, count - 1, increment, start),)
                pc = start
                break
            stack = stack[:-1]
            pc = back
        return pc, stack

    def push(self, stack, entry):
        stack = stack + (entry,)
        kind = entry[0]
        level = sum(1 for e in stack if e[0] == kind)
        self.depth[kind] = max(self.depth[kind], level)
        if level > LIMITS[kind]:
            self.note(
                "%s stack %d deep at address %d (limit %d)"
                % (kind, level, entry[5] - 1 if kind != "call" else entry[2] - 1, LIMITS[kind])
            )
        return stack

    def run(self):
        outputs = self.program["outputs"]
        writes = tuple((r, 0, 0, 0, 0) for r in outputs)
        longest = self.walk(self.program["entry"], (), writes, False, 0)
        return longest

    def walk(self, pc, stack, writes, last_mova, guard):
        key = (pc, stack, writes, last_mova)
        for registers, results in self.memo.get(key, {}).items():
            known = results.get(tuple(self.ints[r][0] for r in registers) if self.ints else ())
            if known:
                self.findings |= known[1]
                self.read.update(registers)
                return known[0]
        findings, read, self.findings, self.read = self.findings, self.read, set(), set()
        steps = self.follow(pc, stack, writes, last_mova, guard)
        registers = tuple(sorted(self.read)) if self.ints else ()
        self.memo.setdefault(key, {}).setdefault(registers, {})[
            tuple(self.ints[r][0] for r in registers)
        ] = steps, frozenset(self.findings)
        self.findings |= findings
        self.read |= read
        return steps

    def follow(self, pc, stack, writes, last_mova, guard):
        if guard > 8192 or len(stack) > sum(LIMITS.values()):
            self.note("control flow exceeds the analysis limit at address %d" % pc)
            return 0
        executed = 0
        while True:
            if pc >= len(self.code) or pc < 0:
                self.note("execution runs past the code at address %d" % pc)
                return executed
            word = self.code[pc]
            op = word >> 26
            executed += 1
            is_mova = op == MOVA
            if is_mova and last_mova:
                self.note("two MOVA instructions run back to back (the second at address %d)" % pc)
            last_mova = is_mova
            if op == END:
                self.check_end(pc, writes)
                return executed
            branches = None  # list of (pc, stack) to continue with
            if op in (IFC, IFU):
                dst, num = word >> 10 & 0xFFF, word & 0xFF
                outcomes = (False, True) if op == IFC else self.bool_choices(word)
                branches = []
                for taken in outcomes:
                    if taken:
                        branches.append(
                            (pc + 1, self.push(stack, ("if", dst, dst + num, 0, 0, pc + 1)))
                        )
                    elif num:
                        branches.append(
                            (dst, self.push(stack, ("if", dst + num, dst + num, 0, 0, pc + 1)))
                        )
                    else:
                        branches.append((dst, stack))
            elif op in (CALL, CALLC, CALLU):
                dst, num = word >> 10 & 0xFFF, word & 0xFF
                outcomes = (
                    (True,) if op == CALL else (False, True) if op == CALLC else self.bool_choices(word)
                )
                branches = []
                for taken in outcomes:
                    if taken:
                        branches.append(
                            (dst, self.push(stack, ("call", dst + num, pc + 1, 0, 0, dst + 1)))
                        )
                    else:
                        branches.append(self.leave_blocks(pc + 1, stack))
            elif op == LOOP:
                dst = word >> 10 & 0xFFF
                index = word >> 22 & 3
                self.read.add(index)
                counts = (0, 1) if self.ints is None else (self.ints[index][0],)
                branches = [
                    (pc + 1, self.push(stack, ("loop", dst + 1, dst + 1, count, 0, pc + 1)))
                    for count in counts
                ]
            elif op in (JMPC, JMPU):
                dst = word >> 10 & 0xFFF
                outcomes = (False, True) if op == JMPC else self.bool_choices(word)
                branches = [
                    (dst, stack) if taken else self.leave_blocks(pc + 1, stack) for taken in outcomes
                ]
            elif op in (BREAK, BREAKC):
                loops = [i for i, e in enumerate(stack) if e[0] == "loop"]
                if not loops:
                    self.note("break outside a loop at address %d" % pc)
                    return executed
                inner = loops[-1]
                out = (stack[inner][1], stack[:inner])
                branches = [out] if op == BREAK else [self.leave_blocks(pc + 1, stack), out]
            if branches is not None:
                longest = 0
                for next_pc, next_stack in branches:
                    longest = max(
                        longest, self.walk(next_pc, next_stack, writes, last_mova, guard + executed)
                    )
                return executed + longest
            written = destination(word, self.descs)
            if written is not None:
                writes = self.record(writes, written)
            turns = stack[-1][3] if stack else 0
            pc, stack = self.leave_blocks(pc + 1, stack)
            if stack and stack[-1][0] == "loop" and stack[-1][3] == turns - 1:  # a loop's way back
                return executed + self.walk(pc, stack, writes, last_mova, guard + executed)

    @staticmethod
    def record(writes, written):
        register, mask = written
        out = []
        for entry in writes:
            if entry[0] == register:
                counts = list(entry[1:])
                for k in range(4):
                    if mask >> (3 - k) & 1:
                        counts[k] = min(2, counts[k] + 1)
                entry = (register, *counts)
            out.append(entry)
        return tuple(out)

    def check_end(self, pc, writes):
        for register, *counts in writes:
            never = "".join(COMPONENTS[k] for k in range(4) if counts[k] == 0)
            twice = "".join(COMPONENTS[k] for k in range(4) if counts[k] > 1)
            if never:
                self.note(
                    "output o%d not written in .%s on a path to END at %d" % (register, never, pc)
                )
            if twice:
                self.note(
                    "output o%d written more than once in .%s on a path to END at %d"
                    % (register, twice, pc)
                )
