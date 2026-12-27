#!/usr/bin/env python3
"""Size and depth of a circuit of rtl/ooo for the F2's FPGA family.

  scripts/ooo_levels.py TOP [NAME=VALUE ...] [--path] FILE.sv ...

Synthesizes with sv2v and Yosys and follows the netlist from register to
register. Levels: a LUT and the read of a LUT RAM count one each, a carry
chain one whatever its length, the multiplexers behind the LUTs of a slice
(MUXF7 to F9) nothing. No placement and no wires: this compares designs,
only Vivado (fpga/scripts/ooo_clock.tcl) says what clock they reach.
--path prints the longest path, and the levels into other registers.
"""

import collections
import json
import re
import subprocess
import sys
import tempfile


def synthesize(top, params, files):
    with tempfile.TemporaryDirectory() as tmp:
        v, net = f"{tmp}/in.v", f"{tmp}/net.json"
        with open(v, "w") as f:
            subprocess.run(["sv2v", "-DSYNTHESIS", *files], stdout=f, check=True)
        sets = "".join(f"chparam -set {p.replace('=', ' ')} {top}; " for p in params)
        # A dear wire (in ps) makes ABC save levels first and LUTs second.
        # flow3 tries the logic as it is written and two ways to rebuild it.
        sets += "scratchpad -set synth_xilinx.abc9.W 3000; "
        sets += "scratchpad -copy abc9.script.flow3 abc9.script; "
        run = subprocess.run(
            ["yosys", "-q", "-p", f"read_verilog {v}; {sets}synth_xilinx -family xcup -flatten "
             f"-noiopad -noclkbuf -top {top}; write_json {net}"], capture_output=True, text=True)
        if run.returncode:
            sys.exit(run.stdout[-2000:] + run.stderr[-2000:])
        with open(net) as f:
            return json.load(f)["modules"][top]


def ram_port(pin):
    """ADDRA and DOA are one port, DPRA3 and DPO, A3 and SPO or O."""
    if pin.startswith(("ADDR", "DO")):
        return pin[-1]
    return "second" if pin.startswith("DP") else "first"


def arcs(cell):
    """Which outputs of a cell depend on which inputs, and the levels between."""
    kind, pins = cell["type"], cell["port_directions"]
    ins = [p for p in pins if pins[p] == "input"]
    outs = [p for p in pins if pins[p] == "output"]
    if kind.startswith("FD"):
        return []
    if kind.startswith("RAM"):  # read address to the data of its port; writes are clocked
        return [(p, q, 1) for p in ins if re.match(r"DPRA|ADDR|A\d*$", p) for q in outs
                if ram_port(p) == ram_port(q)]
    if kind.startswith("CARRY"):
        return [(p, q, 0 if p.startswith("C") else 1) for p in ins for q in outs]
    cost = 0 if re.match(r"MUXF|INV$", kind) else 1
    return [(p, q, cost) for p in ins for q in outs]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    files = [a for a in args if a.endswith(".sv")]
    params = [a for a in args if "=" in a]
    tops = [a for a in args if a not in files + params]
    if len(tops) != 1 or not files:
        sys.exit(__doc__)
    net = synthesize(tops[0], params, files)
    cells = net["cells"]

    names = {}  # of a net: the shortest one, Yosys' own only if there is no other
    for name, n in net["netnames"].items():
        for i, bit in enumerate(n["bits"]):
            label = f"{name}[{i}]" if len(n["bits"]) > 1 else name
            key = (n["hide_name"], len(label), label)
            names[bit] = min(names.get(bit, key), key)

    edges, waiting = collections.defaultdict(list), collections.Counter()
    for name, c in cells.items():
        for p, q, cost in arcs(c):
            for a in c["connections"][p]:
                for b in c["connections"][q]:
                    if isinstance(a, int) and isinstance(b, int):  # else a constant
                        edges[a].append((b, cost, name))
                        waiting[b] += 1
    level, came = collections.Counter(), {}
    ready = [n for n in edges if not waiting[n]]
    while ready:
        a = ready.pop()
        for b, cost, name in edges[a]:
            if b not in came or level[a] + cost > level[b]:
                level[b], came[b] = level[a] + cost, (a, name)
            waiting[b] -= 1
            if not waiting[b]:
                ready.append(b)
    if any(waiting.values()):
        sys.exit("combinational loop")

    # A path ends in a register or a RAM write. groups: by the name of the register.
    loads, ends, groups = collections.Counter(), {}, collections.Counter()
    for c in cells.values():
        into = re.sub(r"\[\d+\]$", "", names[c["connections"]["Q"][0]][2]) if "Q" in c["connections"] else c["type"]
        for p, d in c["port_directions"].items():
            if d == "input":
                for n in c["connections"][p]:
                    loads[n] += 1
                    if isinstance(n, int) and c["type"].startswith(("FD", "RAM")):
                        ends[n] = level[n]
                        groups[into] = max(groups[into], level[n])
    count = collections.Counter(c["type"] for c in cells.values())
    luts = sum(k for t, k in count.items() if re.match(r"LUT\d", t))
    ram_luts = {"RAM32M16": 8, "RAM64M8": 8, "RAM32M": 4, "RAM64M": 4, "RAM32X1D": 2, "RAM64X1D": 2,
                "RAM128X1D": 4, "RAM32X1S": 1, "RAM64X1S": 1}
    ram = sum(k * ram_luts[t] for t, k in count.items() if t.startswith("RAM"))
    regs = sum(k for t, k in count.items() if t.startswith("FD"))
    worst = max(ends.values())
    print(f"{' '.join(tops + params)}: levels {worst} ({sum(v == worst for v in ends.values())} ends), "
          f"LUTs {luts} + {ram} as RAM, registers {regs}", flush=True)
    if "--path" in sys.argv:
        n = max(ends, key=ends.get)
        steps = []
        while n in came:
            steps.append(f"  {level[n]:2} {cells[came[n][1]]['type']:9} {names[n][2]}, {loads[n]} loads")
            n = came[n][0]
        print(f"     register  {names[n][2]}, {loads[n]} loads")
        print("\n".join(reversed(steps)))
        print("  into: " + ", ".join(f"{g} {lv}" for g, lv in groups.most_common(12)))


if __name__ == "__main__":
    main()
