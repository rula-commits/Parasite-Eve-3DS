#!/usr/bin/env python3
"""Parasite Eve for New Nintendo 3DS: recompilation kit.

Downloads the game's native source from its authors, adds the 3DS files in
port/, and builds a .3dsx.
No game data is needed to build, and none is put in the result.
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor

KIT = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(KIT, 'scripts'))
from sources import game_sources, mod_sources, psyz_sources

GAME_URL = 'https://github.com/khasinski/parasite-eve-pc'
GAME_REV = 'adea150'
ARCH = '-march=armv6k -mtune=mpcore -mfloat-abi=hard -mfpu=vfp -mtp=soft'.split()
W = '.exe' if os.name == 'nt' else ''

def run(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        sys.exit('\nFAILED: ' + ' '.join(map(str, cmd[:6])) + ' ...')

def out(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout.strip()

def find_tools(args):
    """Returns compiler paths, include folders, libraries and link flags."""
    dkp = os.environ.get('DEVKITPRO') or ('C:/devkitPro' if os.name == 'nt' else '/opt/devkitpro')
    if os.name == 'nt' and dkp.startswith('/opt'):
        dkp = 'C:/devkitPro'
    t = args.toolchain and os.path.abspath(args.toolchain)
    if t:  # libraries built from source, see docs
        p = lambda *a: os.path.join(t, *a)
        nl = p('nlout', 'arm-none-eabi')
        libgcc = out(['arm-none-eabi-gcc', *ARCH, '-print-libgcc-file-name'])
        return dict(cc='arm-none-eabi-gcc', ar='arm-none-eabi-ar', strip='arm-none-eabi-strip', picasso=p('picasso', 'picasso'),
                    tdsx=p('3dstools', '3dsxtool'), smdh=p('3dstools', 'smdhtool'), icon=p('libctru', 'libctru', 'default_icon.png'),
                    inc=[nl + '/include', p('libctru/libctru/include'), p('citro3d/include')],
                    link=['-nostartfiles', '-nostdlib', '-T', p('devkitarm-crtls', '3dsx.ld'), '-Wl,-d,--emit-relocs,--use-blx,--gc-sections',
                          p('obj', '3dsx_crt0.o'), *[out(['arm-none-eabi-gcc', *ARCH, '-print-file-name=' + c]) for c in ('crti.o', 'crtbegin.o', 'crtend.o', 'crtn.o')]],
                    libs=['-L' + p('lib'), '-L' + nl + '/lib', '-Wl,--start-group', '-lcitro3d', '-lctru', '-lm', '-lc', '-lsysbase', libgcc, '-Wl,--end-group'])
    if not os.path.isdir(dkp + '/devkitARM'):
        sys.exit('devkitPro was not found. Run the setup step in README first (package "3ds-dev").')
    b = dkp + '/devkitARM/bin/arm-none-eabi-'
    tool = dkp + '/tools/bin/'
    return dict(cc=b + 'gcc' + W, ar=b + 'ar' + W, strip=b + 'strip' + W, picasso=tool + 'picasso' + W, tdsx=tool + '3dsxtool' + W,
                smdh=tool + 'smdhtool' + W, icon=dkp + '/libctru/default_icon.png', inc=[dkp + '/libctru/include'],
                link=['-specs=3dsx.specs', '-Wl,--gc-sections'],
                libs=['-L' + dkp + '/libctru/lib', '-lcitro3d', '-lctru', '-lm'], dkp=dkp)

def fetch(game):
    if not os.path.isdir(os.path.join(game, '.git')):
        print('Downloading the game source from', GAME_URL)
        run(['git', 'clone', '-q', GAME_URL, game])
        run(['git', '-C', game, 'checkout', '-q', GAME_REV])
    psyz = os.path.join(game, 'third_party', 'psyz')
    if not os.path.exists(os.path.join(psyz, 'psyz', 'CMakeLists.txt')):
        run(['git', '-C', game, 'submodule', 'update', '--init', 'third_party/psyz'])
    if not os.path.exists(os.path.join(psyz, 'external', 'SDL', 'CMakeLists.txt')):
        # Only its headers are needed, so without its history.
        if subprocess.run(['git', '-C', psyz, 'submodule', 'update', '--init', '--depth', '1', 'external/SDL']).returncode:
            run(['git', '-C', psyz, 'submodule', 'update', '--init', 'external/SDL'])

def patch(game):
    """Small edits for a 32-bit console. Each must match, so a changed source is noticed."""
    edits = [
        # Two size checks written for 64-bit pointers; the structures themselves are unused.
        ('src/overlays/scene_e22_liberty/scene_e22_shared.h', r'PE1_STATIC_ASSERT\([^;]*?scene_e22_callback_record_\w+\);\n', '', 2),
        ('src/overlays/scene_e22_liberty/scene_e22_shared.h', r'PE1_STATIC_ASSERT\([^;]*?scene_e22_range_callback_(?:callback_offset|state_size)\);\n', '', 2),
        # Disc reads go through the kit's cache.
        ('src/main/cdrom/scene_assets.c', r'pe_seek\(disc->stream,\(int64_t\)offset,SEEK_SET\)==0 &&\s*fread\(data,1,size,disc->stream\)==size', 'Port_DiscRead(disc->stream,offset,data,size)', 1),
        ('src/main/cdrom/scene_assets.c', r'#define pe_seek fseek\n', '#define pe_seek fseek\nint Port_DiscRead(FILE *, uint64_t, void *, size_t);\nvoid Port_DiscForget(FILE *);\n', 1),
        ('src/main/cdrom/scene_assets.c', r'if \(disc->stream\) fclose\(disc->stream\);', 'if (disc->stream) { Port_DiscForget(disc->stream); fclose(disc->stream); }', 1),
        # The SD card's file system has no links: a new save companion is renamed into place.
        ('include/pe1/host_file_io.h', r'\{if\(link\(a,b\)\)return 0;unlink\(a\);return 1;\}', '{struct stat s;return stat(b,&s)&&!rename(a,b);}', 1),
        # Where each packet stands in the sorted list, for the 3D screen.
        ('third_party/psyz/psyz/src/psyz/libgpu.c', r'(// fast path for 32-bit systems\n)(\s+while \(1\) \{\n\s+if \(env->len > 0\) \{\n[^}]*\})', r'\1        Port_ListStart();\2 else Port_ListPlace(env);', 1),
        ('third_party/psyz/psyz/src/psyz/libgpu.c', r'static void GPU_Enqueue\(u_long\* packets\) \{', 'void Port_ListStart(void);\nvoid Port_ListPlace(const void*);\nstatic void GPU_Enqueue(u_long* packets) {', 1),
        # Memory for what only other machines use: finer corners for all shapes, and a queue of commands. 20 MB more for textures.
        ('third_party/psyz/psyz/src/psyz/libgte.c', r'65536u /\* PC-side skins', '1024u /* PC-side skins', 1),
        ('third_party/psyz/psyz/src/psyz/libgpu.c', r'static u_long queue_buf\[0x100000\];', 'static u_long queue_buf[0x8000];', 1),
        # The same sound in a fraction of the time.
        ('third_party/psyz/psyz/src/psyz/psyz_spu.c', r'memset\(&spu, 0, sizeof\(spu\)\);', '(memset(&spu, 0, sizeof(spu)), SpuFastReset());', 2),
        ('third_party/psyz/psyz/src/psyz/psyz_spu.c', r'// Full SPU state\n', 'static void SpuFastReset(void);\n// Full SPU state\n', 1),
        ('third_party/psyz/psyz/src/psyz/psyz_spu.c', r'void Psyz_SpuPullSamples\(', '#include "spu_3ds.inc"\nvoid Psyz_SpuPullSamples(', 1),
        ('third_party/psyz/psyz/src/psyz/psyz_spu.c', r'for \(int i = 0; i < num_frames; i\+\+\) \{\s*spu_tick\(&out\[i \* 2\]\);\s*\}',
         'for (int i = 0; i < num_frames; i += STRETCH) SpuStretch(&out[i * 2], num_frames - i < STRETCH ? num_frames - i : STRETCH);', 1),
        # A finished picture goes to the screen at once, and room loads are timed.
        # A save counts only once it has been read back from the card.
        ('mods/host/pe_extension_store.c', r'if\(ok\)ok=pe_profile_replace\(temp,path\);if\(!ok\)', 'if(ok)ok=pe_profile_replace(temp,path);if(ok)ok=Port_SameFile(path,bytes,total);if(!ok)', 1),
        ('mods/host/pe_extension_store.c', r'int pe_checkpoint_write\(', 'int Port_SameFile(const char *,const void *,unsigned);\nint pe_checkpoint_write(', 1),
        ('src/main/boot/frame_loop.c', r'Psyz_PgxpNextFrame\(\);', 'Psyz_PgxpNextFrame();\n            Port_FrameStart();', 1),
        ('src/main/boot/frame_loop.c', r'int startup=Draw_InitPipeline\(\);', 'Port_SceneLoad(1);\n    int startup=Draw_InitPipeline();\n    Port_SceneLoad(0);', 1),
        ('src/main/boot/frame_loop.c', r'int Boot_RunFrame\(void\)\n\{', 'void Port_FrameStart(void);\nvoid Port_SceneLoad(int);\nint Boot_RunFrame(void)\n{', 1),
        # Searches along a wall that would never end if the wall had no length.
        ('src/main/field/actor_collision.c', r'for \(radius = 0; ; radius\+\+\)', 'for (radius = 0; radius < 4096; radius++)', 2),
        # Faster black fades around doors.
        ('src/main/render/camera.c', r'(fadeMode = 2;\s*g_ScreenTint\.blendMode = 2;\s*g_ScreenTint\.duration = )arg0;', r'\1Port_FadeFrames((int)arg0);', 1),
        ('src/main/render/camera.c', r'(targetB = 0;\s*g_ScreenTint\.duration = )arg0;', r'\1Port_FadeFrames((int)arg0);', 1),
        ('src/main/render/camera.c', r'int CdRom_SetSeekPos\(unsigned int arg0\) \{', 'int Port_FadeFrames(int);\nint CdRom_SetSeekPos(unsigned int arg0) {', 1),
    ]
    # A work folder from an older kit starts again from the original files.
    want = hashlib.sha256(repr((GAME_REV, edits)).encode()).hexdigest()[:8]
    stamp = os.path.join(os.path.dirname(game), 'patches.txt')
    if os.path.exists(stamp) and open(stamp).read() == want:
        return want
    run(['git', '-C', game, 'checkout', '-q', '-f', GAME_REV])
    run(['git', '-C', os.path.join(game, 'third_party', 'psyz'), 'checkout', '-q', '-f', 'HEAD'])
    for path, pattern, new, count in edits:
        full = os.path.join(game, path)
        text = open(full, encoding='utf-8').read()
        text, n = re.subn(pattern, new, text)
        if n != count:
            sys.exit('The game source has changed: %s (%d of %d edits matched)' % (path, n, count))
        open(full, 'w', encoding='utf-8', newline='\n').write(text)
    open(stamp, 'w').write(want)
    return want

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--work', default=os.path.join(KIT, 'work'))
    ap.add_argument('--out', default=os.path.join(KIT, 'out'))
    ap.add_argument('--toolchain', help='folder with libraries built from source instead of devkitPro')
    ap.add_argument('--selftest', action='store_true', help='build the renderer check instead of the game')
    ap.add_argument('--touchtest', action='store_true', help='with boot-test.txt, also try the touch screen on made-up data')
    ap.add_argument('--cia', action='store_true', help='also pack a .cia for the HOME Menu of your own console (needs makerom)')
    args = ap.parse_args()
    makerom = shutil.which('makerom') or next((p for p in (os.path.join(KIT, 'makerom'), os.path.join(KIT, 'makerom.exe')) if os.path.isfile(p)), None)
    args.cia = args.cia or bool(makerom and os.path.dirname(makerom) == KIT) # put beside this file: no option needed
    if args.cia and not makerom:
        sys.exit('The .cia needs makerom. Download it from https://github.com/3DSGuy/Project_CTR/releases\nand put it next to build.py.')
    work, game = os.path.abspath(args.work), os.path.join(os.path.abspath(args.work), 'game')
    os.makedirs(work, exist_ok=True)
    os.makedirs(args.out, exist_ok=True)
    t = find_tools(args)
    fetch(game)
    patches = patch(game)
    gen = os.path.join(work, 'gen')
    os.makedirs(gen, exist_ok=True)
    run([sys.executable, os.path.join(KIT, 'scripts', 'make_loop.py'), os.path.join(game, 'src/main/boot/main.c'), os.path.join(gen, 'main_loop.inc')])
    run([t['picasso'], '-o', os.path.join(gen, 'ps1.shbin'), os.path.join(KIT, 'port', 'ps1.v.pica')])
    sh = open(os.path.join(gen, 'ps1.shbin'), 'rb').read()
    open(os.path.join(gen, 'ps1_shbin.h'), 'w').write(
        'static const unsigned char ps1_shbin[] __attribute__((aligned(4))) = {%s};\nstatic const unsigned ps1_shbin_size = %d;\n' % (','.join(map(str, sh)), len(sh)))
    # This compiler calls 32-bit integers "long"; the game expects "int".
    open(os.path.join(gen, 'int32.h'), 'w').write(
        '#ifndef __ASSEMBLER__\n#undef __INT32_TYPE__\n#define __INT32_TYPE__ int\n#undef __UINT32_TYPE__\n#define __UINT32_TYPE__ unsigned int\n#endif\n')
    if args.toolchain:
        os.makedirs(os.path.join(args.toolchain, 'obj'), exist_ok=True)
        run([t['cc'], *ARCH, '-x', 'assembler-with-cpp', '-c', os.path.join(args.toolchain, 'devkitarm-crtls/3dsx_crt0.s'), '-o', os.path.join(args.toolchain, 'obj', '3dsx_crt0.o')])

    psyz = os.path.join(game, 'third_party', 'psyz')
    base = [t['cc'], *ARCH, '-include', os.path.join(gen, 'int32.h'), '-O2', '-std=gnu11', '-fsigned-char', '-fwrapv', '-D__3DS__', '-D__psyz', '-mword-relocations',
            '-ffunction-sections', '-fdata-sections', '-fno-strict-aliasing', '-fomit-frame-pointer', '-Wno-all', '-Werror=implicit-function-declaration',
            '-Wno-incompatible-pointer-types', '-Wno-int-conversion', '-Wno-implicit-int', '-Wno-return-mismatch'] # errors since GCC 14
    base += sum([['-isystem', i] for i in t['inc']], [])
    # Other compiler options, other object files.
    obj = os.path.join(work, 'obj-' + hashlib.sha256(' '.join(base + [patches]).encode()).hexdigest()[:8])
    os.makedirs(obj, exist_ok=True)
    libinc = ['-I' + os.path.join(psyz, 'psyz/include'), '-I' + os.path.join(psyz, 'external/SDL/include'), '-I' + os.path.join(game, 'third_party/libchdr/include')]
    gameinc = ['-DPE_MODS=1', '-I' + os.path.join(game, 'include')]
    modinc = ['-DPE_COMBAT_PRESETS=1'] + ['-I' + os.path.join(game, 'mods', d) for d in ('host', 'import/core', 'pe_qol')]
    portinc = ['-I' + os.path.join(psyz, 'psyz/src'), '-I' + gen, '-I' + os.path.join(KIT, 'port')]
    port = lambda n: os.path.join(KIT, 'port', n)
    jobs = []
    if args.selftest:
        jobs += [(port(n), portinc + libinc) for n in ('gpu_3ds.c', 'plat_3ds.c', 'selftest_3ds.c', 'mdec_3ds.c', 'mdec_ref_3ds.c', 'disc_3ds.c')]
        jobs += [(os.path.join(psyz, 'psyz/src/platform/sdl3_software.c'), portinc + libinc)]
    else:
        jobs += [(os.path.join(game, s), gameinc + libinc + ['-D' + x for x in d]) for s, d in game_sources(game)]
        jobs += [(os.path.join(game, s), libinc) for s in psyz_sources(game) if not s.replace('\\', '/').endswith('psyz/libpress.c')]
        jobs += [(os.path.join(psyz, 'psyz/src/psyz', n), libinc + ['-I' + os.path.join(KIT, 'port')]) for n in ('libgte_sw_sqrt.c', 'psyz_spu.c')]
        jobs += [(os.path.join(psyz, 'psyz/src/platform/plat_unix.c'), libinc)]
        jobs += [(port(n), portinc + libinc) for n in ('gpu_3ds.c', 'plat_3ds.c', 'chd_3ds.c', 'mdec_3ds.c', 'disc_3ds.c')]
        jobs += [(port('file_3ds.c'), []), (port('sdl_3ds.c'), libinc)]
        jobs += [(os.path.join(game, s), gameinc + modinc + libinc) for s in mod_sources()]
        jobs += [(port(n), gameinc + modinc + libinc + ['-I' + os.path.join(KIT, 'port')]) for n in ('extras_3ds.c', 'place_3ds.c', 'camera_3ds.c')]
        jobs += [(port(n), gameinc + libinc + ['-I' + gen, '-I' + os.path.join(KIT, 'port'), '-DPE_VERSION="3ds"'] + (['-DTOUCH_TEST'] if args.touchtest else [])) for n in ('main_3ds.c', 'touch_3ds.c', 'depth_3ds.c', 'fine_3ds.c')]
    stamp = max(os.path.getmtime(port(n)) for n in os.listdir(os.path.join(KIT, 'port')) if n.endswith(('.h', '.inc')))
    if args.touchtest:
        stamp = time.time()
    todo, objs = [], []
    for src, flags in jobs:
        tag = re.sub(r'\W+', '_', os.path.relpath(src, KIT if src.startswith(KIT + os.sep + 'port') else game) + ''.join(f for f in flags if 'OVERLAY' in f))
        o = os.path.join(obj, ('t_' if args.selftest else 'd_' if args.touchtest and tag.startswith('port') else '') + tag + '.o')
        objs.append(o)
        if not os.path.exists(o) or os.path.getmtime(o) < max(os.path.getmtime(src), stamp if 'port' in tag or 'psyz_spu' in tag else 0):
            todo.append((src, flags, o))
    print('Compiling %d of %d files' % (len(todo), len(jobs)))
    def one(j):
        r = subprocess.run(base + j[1] + ['-c', j[0], '-o', j[2]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return (j[0], r.stdout) if r.returncode else None
    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        bad = [r for r in ex.map(one, todo) if r]
    if bad:
        for s, e in bad[:12]:
            print('---', s, '\n' + '\n'.join([l for l in e.splitlines() if 'error' in l][:6]))
        sys.exit('%d files did not compile' % len(bad))
    name = 'selftest' if args.selftest else 'touchtest' if args.touchtest else 'parasite-eve'
    elf = os.path.join(work, name + '.elf')
    rsp = os.path.join(work, 'objects.txt') # names from the work folder: devkitPro's compiler for Windows cannot read /c/...
    open(rsp, 'w').write('\n'.join('"%s"' % os.path.relpath(o, work).replace('\\', '/') for o in objs))
    run([t['cc'], *ARCH, *t['link'], '@objects.txt', *t['libs'], '-Wl,--wrap=rename', *([] if args.selftest else ['-Wl,--wrap=Mouse_NoteDialogueChoice,--wrap=Save_DeserializeTail,--wrap=Scene_SetStoryDay,--wrap=abort,--wrap=pe_log', '-Wl,--wrap=Render_TransformMorphVertices,--wrap=Psyz_GteCopyPgxpSxy,--wrap=Render_DrawActorShadow,--wrap=RotTransPers']), '-Wl,-Map,' + name + '.elf.map', '-o', name + '.elf'], cwd=work)
    smdh = os.path.join(work, name + '.smdh')
    run([t['smdh'], '--create', 'Parasite Eve', 'Native port for New 3DS', 'recompilation kit', os.path.join(KIT, 'cia', 'icon.png'), smdh], stdout=subprocess.DEVNULL)
    dst = os.path.join(args.out, name + '.3dsx')
    run([t['tdsx'], elf, dst, '--smdh=' + smdh])
    print('Built', dst, '%.1f MB' % (os.path.getsize(dst) / 1e6))
    if args.cia and name == 'parasite-eve':
        dst = os.path.join(args.out, name + '.cia')
        run([makerom, '-f', 'cia', '-target', 't', '-rsf', os.path.join(KIT, 'cia', 'cia.rsf'), '-elf', elf, '-icon', smdh,
             '-banner', os.path.join(KIT, 'cia', 'banner.bnr'), '-o', dst])
        print('Built', dst, '%.1f MB' % (os.path.getsize(dst) / 1e6), '(for your own console: please do not share it)')

if __name__ == '__main__':
    main()
