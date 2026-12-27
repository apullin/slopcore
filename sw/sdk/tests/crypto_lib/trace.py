"""Reads the simulator's lists of executed instructions (+slop_trace, format in
docs/VERIFICATION.md) of crypto_lib_test, one for each set of secrets. Whatever
the secrets, every operation must execute the same instructions in the same
cycles, load and store at the same addresses, and multiply and divide the same
numbers. So no branch, no table lookup and no slow division depends on a
secret. Vector instructions are not allowed: trap handlers could not use the
library.

  python3 trace.py trace0.txt trace1.txt ...
"""
import sys

MSCRATCH = "c340"  # the test writes the number of the operation here, then 0


def public_operands(insn, x):
    """The registers that decide where an instruction loads from, or how long
    it might take."""
    opcode, rs1, rs2 = insn & 0x7f, insn >> 15 & 31, insn >> 20 & 31
    if insn & 3 != 3:  # compressed: loads from [register] and from [sp]
        if insn >> 13 in (1, 2, 3, 4) and insn & 3 == 0:
            return x[8 + (insn >> 7 & 7)]
        return x[2] if insn >> 13 in (1, 2, 3) and insn & 3 == 2 else 0
    if opcode in (0x03, 0x07):
        return x[rs1]
    if opcode in (0x33, 0x3b) and insn >> 25 == 1:
        return x[rs1], x[rs2]
    return 0


def read(path):
    """{operation: [[cycle, pc, operands, stores ...] of each instruction]}"""
    runs, operation, start = {}, 0, 0
    x = [0] * 32
    with open(path) as trace:
        for line in trace:
            kind, cycle, _, pc, insn, *effects = line.split()
            if kind != "I":
                sys.exit(f"{path}: trap: {line}")
            step = [int(cycle) - start, pc, public_operands(int(insn, 16), x)]
            if operation:
                runs[operation].append(step)
            for effect in effects:
                name, value = effect.split("=")
                if name[0] == "x":
                    x[int(name[1:])] = int(value, 16)
                elif name[0] == "m":
                    step.append(name)
                elif name[0] == "v" and operation:
                    sys.exit(f"{path}: operation {operation}: vector instruction at {pc}")
                elif name == MSCRATCH:
                    operation, start = int(value, 16), int(cycle)
                    if operation:
                        runs[operation] = []
    return runs


first, *others = map(read, sys.argv[1:])
if not others or len(first) < 2 or not all(first.values()):
    sys.exit("too few runs")
for path, runs in zip(sys.argv[2:], others):
    if runs.keys() != first.keys():
        sys.exit(f"{path}: other operations than in {sys.argv[1]}")
    for operation, steps in runs.items():
        want = first[operation]
        if steps != want:
            i = next((i for i, (a, b) in enumerate(zip(steps, want)) if a != b),
                     min(len(steps), len(want)))
            sys.exit(f"operation {operation} (ops[] in crypto_lib_test.c), instruction {i} "
                     f"[cycle, pc, ...]: {steps[i:i + 1]} in {path}, "
                     f"{want[i:i + 1]} in {sys.argv[1]}")
print(f"crypto_trace PASS ({len(first)} operations, {sum(map(len, first.values()))} instructions, "
      f"the same with {len(others) + 1} sets of secrets)")
