#!/usr/bin/env python3
"""Keep loops that only wait for an interrupt in the interpreter.

    waits.py PROJECT_DIR ROM [RECORDED.json ...]

The engine skips through such a loop when it interprets it, but converted code
spins in it until the frame ends. It costs nothing to interpret the rest of the
routine: what it calls still runs converted. With recordings, this also shows
the instructions that were interpreted most.
"""
import collections, json, os, sys

sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../snesrecomp/tools/compile_list'))
from rommap import RomMap  # noqa: E402
from stack_idioms import apply, compiled_functions, decode_block  # noqa: E402

DIRECT = {0xA5, 0xA6, 0xA4, 0x24, 0xC5, 0xE4, 0xC4, 0x25, 0x05}
ABSOLUTE = {0xAD, 0xAE, 0xAC, 0x2C, 0xCD, 0xEC, 0xCC, 0x2D, 0x0D, 0xAF}
HARMLESS = {0x29, 0xC9, 0xE0, 0xC0, 0x89, 0x09, 0xEA, 0xC2, 0xE2}
BRANCHES = {0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xD0, 0xF0, 0x80}


def target(pc, op, arg):
    if op in BRANCHES:
        return pc & 0xFF0000 | (pc + 2 + arg[0] - (arg[0] & 0x80) * 2) & 0xFFFF
    if op == 0x4C:
        return pc & 0xFF0000 | arg[0] | arg[1] << 8


def waits(rom, blocks):
    """Where a loop of this routine starts that reads work RAM and does nothing else."""
    code = {}
    for block in blocks:
        for pc, op, arg, *_ in decode_block(rom, *block):
            code.setdefault(pc, (op, arg))
    order = sorted(code)
    for at, pc in enumerate(order):
        start = target(pc, *code[pc])
        if start is None or start not in code or not pc - 24 <= start <= pc:
            continue
        body = [code[p] for p in order[order.index(start):at + 1]]
        reads = [op for op, arg in body if op in DIRECT or op in ABSOLUTE and (arg[1] < 0x20 or arg[-1] == 0x7E)]
        if reads and all(op in DIRECT or op in ABSOLUTE and (arg[1] < 0x20 or arg[-1] == 0x7E) or op in HARMLESS
                         or op in BRANCHES or op == 0x4C for op, arg in body):
            yield start


def main():
    project, rom_path, *recordings = sys.argv[1:]
    rom = RomMap(open(rom_path, 'rb').read())
    found = {}
    for (name, entry, m, x), blocks in compiled_functions(os.path.join(project, 'src/gen')).items():
        why = sorted({f'W ${pc:06X} waits for an interrupt' for pc in waits(rom, blocks)})
        if why:
            found.setdefault((name, entry), (m, x, why))
    for (_, entry), (_, _, why) in found.items():
        print(f'${entry:06X}:', '; '.join(w[2:] for w in why))
    if recordings:
        counts = collections.Counter()
        for path in recordings:
            for cost in json.load(open(path)).get('costs', []):
                if cost.get('processor') == 'snes_cpu':
                    counts[int(cost['target_pc24'], 16), cost['entry_mx']] += cost['interpreted_instructions']
        print('Interpreted most, of', sum(counts.values()))
        for (pc, widths), count in counts.most_common(24):
            code = bytes(rom.byte(pc + i) or 0 for i in range(6)).hex(' ') if rom.offset(pc) is not None else 'RAM'
            print(f'  ${pc:06X} {widths} {count:9d}  {code}')
    changed = apply(os.path.join(project, 'recomp/symbols.toml'), found)
    print(f'{len(changed)} routine(s) with a wait set to interpreted')


if __name__ == '__main__':
    main()
