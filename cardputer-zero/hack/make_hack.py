#!/usr/bin/env python3
"""Convert a patched Super Mario World into a native program's project.

    make_hack.py ROM HACK NAME WORK_DIR [--jobs N] [--ran FILE ...]

ROM is the original. HACK is a .bps or .ips patch for it, or a ROM that is
already patched. This applies the patch, finds the game's code, and builds with the engine's own
tools. Code that cannot be found or converted runs in the engine's interpreter.
--ran: a list of such code that a run on the device recorded.
Everything made here is derived from the ROM and the patch: keep it private.
"""
import argparse, hashlib, json, os, re, shutil, subprocess, sys, zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ENGINE = ROOT / 'snesrecomp'
TOOLS = ENGINE / 'tools'
STOCK = '0838e531fe22c077528febe14cb3ff7c492f1f5fa8de354192bdff7137c27f5b'
# The original's two "jump to entry A of the list after this call" routines.
DISPATCH = ['--dispatch-ptr', '0086DF', '--dispatch-ptr-long', '0086FA']


def fail(text):
    print(f'\n{text}', file=sys.stderr)
    raise SystemExit(1)


def run(*argv, **options):
    path = os.pathsep.join(filter(None, [str(HERE / 'python'), os.environ.get('PYTHONPATH')]))
    return subprocess.run([str(a) for a in argv], check=True, env=dict(os.environ, PYTHONPATH=path), **options)


def patched(rom, path):
    patch = path.read_bytes()
    if path.suffix.lower() in ('.sfc', '.smc'):
        return patch[512:] if len(patch) % 1024 == 512 else patch
    sys.path.insert(0, str(TOOLS / 'build_rom'))
    import patch as patcher
    try:
        return patcher.apply(rom, patch)[0]
    except patcher.PatchError as error:
        fail(f'The patch does not fit this ROM: {error}')


def entries(rom, image, work):
    """Where code starts in the original game. A hack keeps most of it, but
    often reaches it in ways that a search from the start cannot follow.
    Places that the hack overwrote are left out."""
    path = work / 'original-entries.txt'
    stock = rom.read_bytes()
    run(sys.executable, '-I', TOOLS / 'compile_list/static_seed.py', '--write-entries', rom, path, *DISPATCH,
        stdout=subprocess.DEVNULL)
    lines = path.read_text().splitlines()
    known = {line.split()[0].upper().zfill(6) for line in lines if line and line[0] != '#'}
    for cfg in sorted((ROOT / 'recomp').glob('bank??.cfg')):
        bank = cfg.stem[4:].upper()
        if bank in ('7E', '7F'):
            continue
        for address in re.findall(r'^func \w+ ([0-9A-Fa-f]{4})\b', cfg.read_text(errors='replace'), re.M):
            at = int(bank, 16) * 0x8000 + int(address, 16) - 0x8000
            if at >= 0 and bank + address.upper() not in known and image[at:at + 4] == stock[at:at + 4]:
                lines.append(f'{bank}{address.upper()} M1X1')
    path.write_text('\n'.join(lines) + '\n')
    return path


def scaffold(project, image, name):
    for folder in ('recomp', 'src'):
        (project / folder).mkdir(parents=True, exist_ok=True)
    for file in ('CMakeLists.txt', 'src/main.c', 'src/profile.c', 'src/profile.h', 'recomp/generate.toml'):
        shutil.copyfile(HERE / file, project / file)
    for file in ('src/second_screen.c', 'src/second_screen.h', 'src/panel_screen.c', 'src/panel_screen.h'):
        shutil.copyfile(ROOT / file, project / file)
    shutil.copyfile(ROOT / 'recomp/launcher/boxart.tga', project / 'cover.tga')
    shutil.copyfile(ROOT / 'config.ini', project / 'config.ini')
    (project / 'src/variables.h').write_text('#pragma once\n#include "types.h"\n')
    (project / 'VERSION').write_text('1.0\n')
    (project / 'recomp/bank00.cfg').write_text(
        'bank = 00\nincludes = common_rtl.h variables.h funcs.h\n')
    (project / 'recomp/symbols.toml').write_text('')
    (project / 'rom_identity.txt').write_text(
        f'rom_file = smw.sfc\nexpected_crc32 = {zlib.crc32(image):08x}\n'
        f'expected_sha256 = {hashlib.sha256(image).hexdigest()}\ngame_id = smw-hack\n')
    (project / 'title.json').write_text(json.dumps({
        'schema': 1, 'executable': 'SuperMarioWorldCardputerZero', 'name': name, 'players': 2,
        'identity': 'rom_identity.txt', 'mods': 'NONE', 'widescreen': False, 'netplay': False,
        'cover': 'cover.tga'}, indent=2) + '\n')
    # The engine asks git which files belong to a project.
    if not (project / '.git').exists():
        run('git', 'init', '-q', project)
    (project / '.gitignore').write_text('src/gen/\n')
    run('git', '-C', project, 'add', '-A')


def build(project, rom, work, jobs, *more):
    run(sys.executable, TOOLS / 'build_game.py', '--title', project, '--rom', rom, '--profile', 'release',
        '--jobs', jobs, '--build-dir', work / 'game', '--cache', HERE.parent / 'build/cache',
        f'--define=-DCMAKE_TOOLCHAIN_FILE={HERE.parent / "aarch64-linux-gnu.cmake"}',
        '--define=-DSNESRECOMP_SDL_BACKEND=SDL2', f'--define=-DRECOMP_UI_ROOT={ROOT / "recomp-ui"}', *more)


def screen(project, rom, work, jobs, ran):
    """Routines that decide at run time where to return to cannot be converted.
    Find them in what was made, leave them to the interpreter, and repeat."""
    for turn in range(4):
        build(project, rom, work, jobs, '--generate-only')
        gen = project / 'src/gen'
        if gen.is_symlink():
            gen.unlink()
        gen.symlink_to(work / 'game/generated')
        out = run(sys.executable, '-I', TOOLS / 'compile_list/stack_idioms.py', project, rom, '--apply',
                  stdout=subprocess.PIPE, text=True).stdout
        waits = run(sys.executable, HERE / 'waits.py', project, rom, *(ran if not turn else []),
                    stdout=subprocess.PIPE, text=True).stdout
        gen.unlink()
        print(out.strip().splitlines()[-1])
        print(waits.strip())
        if not turn:
            (work / 'report.txt').write_text(waits)
        if re.search(r'^0 routine\(s\) set to interpreted', out, re.M) and re.search(r'^0 routine', waits, re.M):
            return
        run('git', '-C', project, 'add', '-A')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('rom', type=Path)
    parser.add_argument('hack', type=Path)
    parser.add_argument('name')
    parser.add_argument('work', type=Path)
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--ran', type=Path, action='append', default=[])
    args = parser.parse_args()
    stock = args.rom.read_bytes()
    if len(stock) % 1024 == 512:
        stock = stock[512:]
    if hashlib.sha256(stock).hexdigest() != STOCK:
        fail(f'{args.rom.name} is not the unchanged US version of Super Mario World, which hacks are made for.')
    if len(stock) > args.hack.stat().st_size and args.hack.suffix.lower() in ('.sfc', '.smc'):
        fail(f'{args.hack.name} is smaller than the original game.')
    image = patched(stock, args.hack)
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    rom, original = work / 'smw.sfc', work / 'original.sfc'
    rom.write_bytes(image)
    original.write_bytes(stock)
    changed = sum(a != b for a, b in zip(stock, image))
    print(f'{args.name}: {len(image) // 1024} KB, {changed} bytes of the original changed')
    if (image[0x7fd5] & 0x0f) == 3:
        print('It uses the SA-1 chip. The code for that chip is always interpreted, so it may be slow.')
    project = work / 'project'
    scaffold(project, image, args.name)
    static = TOOLS / 'compile_list/static_seed.py'
    out = run(sys.executable, '-I', static, project, rom, '--entries', entries(original, image, work), *DISPATCH,
              stdout=subprocess.PIPE, text=True).stdout
    print(out.strip().splitlines()[-1])
    if args.ran:
        run(sys.executable, '-I', TOOLS / 'compile_list/dyn_seed.py', project, rom, *args.ran)
    run('git', '-C', project, 'add', '-A')
    screen(project, rom, work, args.jobs, args.ran)
    build(project, rom, work, args.jobs)


if __name__ == '__main__':
    try:
        main()
    except (OSError, subprocess.CalledProcessError) as error:
        fail(f'The hack could not be built: {error}')
