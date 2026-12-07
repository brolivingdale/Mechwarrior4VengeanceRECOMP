"""Build MW4x64.exe on Windows with LLVM-MinGW.
   Set MW4X64_CC to the compiler executable when building outside the development workspace.
   Output: bin\\MW4x64.exe ; log: build_win.log"""
import os, sys, zipfile, subprocess, concurrent.futures, time, hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_CC = os.path.join(HERE, '..', '..', 'tools', 'llvm-mingw-20261104-ucrt-x86_64', 'bin', 'x86_64-w64-mingw32-clang.exe')
CC = os.path.abspath(os.environ.get('MW4X64_CC') or DEFAULT_CC)
STAGE = os.environ.get('MW4X64_STAGE_DIR')
OUTPUT = os.path.abspath(STAGE) if STAGE else os.path.join(HERE, 'bin')
os.makedirs(OUTPUT, exist_ok=True)
LOG = open(os.path.join(OUTPUT if STAGE else HERE, 'build_win.log'), 'w', buffering=1)
def log(*a):
    s = ' '.join(str(x) for x in a); print(s); LOG.write(s + '\n')
# c575: plain builds are -O2 now (the PGO builds were already -O2 and ran fine since c409; -O1 left the lifted game code
# 20-30 % slower, the main cost in heavy missions such as ruin01). MW4X64_OPT=1 before build_win.bat = the old -O1 build.
OPT = '-O1' if os.environ.get('MW4X64_OPT') == '1' else '-O2'
CFLAGS = [OPT, '-w', '-ffp-contract=off', '-fno-strict-aliasing', '-D_FORTIFY_SOURCE=0']
# c409: LLVM backend bug (clang 18 and this clang 23): the x86 pass "fixup-byte-word-insts" turns a partial byte load into
# a zero-extending load when it wrongly thinks the upper bits are dead, e.g. lifted "mov dl,[edx]" lost edx's upper 24
# bits at -O2 (found by the c409 differential test; 555 such instructions in the lifted code). Always off.
NOBW = ['-mllvm', '-fixup-byte-word-insts=false']
CFLAGS += NOBW
# c409: ThinLTO (cross-file inlining of the lifted functions; with the CPUR restrict pointer the register copying around
# calls into small functions disappears). MW4X64_LTO=0 = separate compilation as before.
LTO = os.environ.get('MW4X64_LTO', '1') != '0'
if LTO: CFLAGS.append('-flto=thin')
if os.environ.get('MW4X64_NORESTRICT') == '1': CFLAGS.append('-DMW4X64_NORESTRICT')
# c384: x87 stack in doubles (fast). set MW4X64_FPT_LONG=1 before build_win.bat to build the old long double way (A/B test)
if os.environ.get('MW4X64_FPT_LONG') == '1': CFLAGS.append('-DFPT_LONG')
# c407: profile-guided optimisation (Core Critical style: measure the real game, let the compiler use it)
#   MW4X64_PGO=gen -> training build bin\MW4x64_pgo_train.exe (objects in obj_pgo_gen), writes pgo\*.profraw when played
#   MW4X64_PGO=use -> merges pgo\*.profraw into pgo\mw4x64.profdata and builds bin\MW4x64.exe with -O2 + the profile
#                     (objects in obj_pgo_use). Plain build_win.bat (no MW4X64_PGO) is the normal build (-O2 since c575, MW4X64_OPT=1 = -O1).
PGO = os.environ.get('MW4X64_PGO', '')
# c575: a plain build_win.bat now makes the PGO-optimised exe whenever training profiles exist (pgo\*.profraw - the
# 11-28 training run covers menus, MechLab and ruin01). Before, every build_win.bat replaced the faster PGO exe with a
# plain one. Functions changed since the training just compile without profile data. MW4X64_PGO=off = plain build.
if PGO == '' and os.path.isdir(os.path.join(HERE, 'pgo')) and any(f.endswith('.profraw') for f in os.listdir(os.path.join(HERE, 'pgo'))):
    PGO = 'use'
if PGO == 'off': PGO = ''
PROFDATA = os.path.join(HERE, 'pgo', 'mw4x64.profdata')
if PGO == 'gen': CFLAGS += ['-fprofile-instr-generate', '-DMW4X64_PGO_GEN']
elif PGO == 'use':
    CFLAGS[0] = '-O2'
    CFLAGS += ['-fprofile-instr-use=' + PROFDATA, '-Wno-profile-instr-unprofiled', '-Wno-profile-instr-out-of-date', '-Wno-backend-plugin']
def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r.returncode, (r.stdout + r.stderr)
def main():
    if not os.path.exists(CC):
        log('compiler not found:', CC); return 1
    log('compiler', CC)
    if PGO == 'use':   # c407: merge the training profiles first
        pd = os.path.join(os.path.dirname(CC), 'llvm-profdata.exe'); raw = [os.path.join(HERE, 'pgo', f) for f in os.listdir(os.path.join(HERE, 'pgo'))] if os.path.isdir(os.path.join(HERE, 'pgo')) else []
        raw = [f for f in raw if f.endswith('.profraw')]
        if not raw: log('no pgo\\*.profraw found - run pgo_1_build_training.bat and pgo_2_play_training.bat first'); return 1
        rc, out = run([pd, 'merge', '-output=' + PROFDATA] + raw)
        if rc: log('llvm-profdata merge FAILED'); log(out[:4000]); return 1
        log('merged %d training profile(s) into %s' % (len(raw), PROFDATA))
    objname = {'gen': 'obj_pgo_gen', 'use': 'obj_pgo_use'}.get(PGO, 'obj')
    gen = os.path.join(HERE, 'gen'); obj = os.path.join(HERE, objname); os.makedirs(obj, exist_ok=True)
    z = os.path.join(HERE, 'gen.zip')
    stamp = os.path.join(gen, '.zipsha')
    zsha = hashlib.sha256(open(z, 'rb').read()).hexdigest()
    if not os.path.exists(stamp) or open(stamp).read() != zsha:
        log('extracting gen.zip'); zipfile.ZipFile(z).extractall(gen); open(stamp, 'w').write(zsha)
    # Replay source-controlled hooks even when generated C was re-extracted.
    from gen_patches import main as apply_gen_patches
    apply_gen_patches(gen)
    flagstamp = os.path.join(obj, '.cflags'); fl = ' '.join(CFLAGS)
    if PGO == 'use': fl += ' profile ' + hashlib.sha256(open(PROFDATA, 'rb').read()).hexdigest()   # new profile -> rebuild everything
    if not os.path.exists(flagstamp) or open(flagstamp).read() != fl:   # c384: other flags -> rebuild everything
        for f in os.listdir(obj):
            if f.endswith('.o'): os.remove(os.path.join(obj, f))
        open(flagstamp, 'w').write(fl)
    log('flags', fl)
    jobs = []
    for f in sorted(os.listdir(gen)):
        if f.endswith('.c'):
            src = os.path.join(gen, f); o = os.path.join(obj, f + '.o')
            if not os.path.exists(o) or os.path.getmtime(o) < os.path.getmtime(src) or os.path.getmtime(o) < os.path.getmtime(os.path.join(HERE, 'rt.h')):
                jobs.append([CC] + CFLAGS + ['-I', HERE, '-c', src, '-o', o])
    for f in ('core.c', 'imports.c', 'mem_win.c', 'render_d3d11.c', 'audio_win.c', 'movie.c'):
        src = os.path.join(HERE, 'host', f); o = os.path.join(obj, 'host_' + f + '.o')
        jobs.append([CC] + CFLAGS + ['-g', '-c', src, '-o', o])
    t0 = time.time(); bad = 0
    log('compiling %d files on %d cores' % (len(jobs), os.cpu_count()))
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for cmd, (rc, out) in zip(jobs, ex.map(run, jobs)):
            name = os.path.basename(cmd[-3])
            if rc: bad += 1; log('FAILED', name); log(out[:4000])
            else: log('ok', name)
    log('compile time %.0f s' % (time.time() - t0))
    if bad: log('BUILD FAILED (%d files)' % bad); return 1
    objs = [os.path.join(obj, f) for f in os.listdir(obj) if f.endswith('.o')]
    exe = os.path.join(OUTPUT, 'MW4x64_pgo_train.exe' if PGO == 'gen' else 'MW4x64.exe')
    ltol = ['-flto=thin', '-Wl,-mllvm,-fixup-byte-word-insts=false', '-Wl,--thinlto-cache-dir=' + os.path.join(obj, 'ltocache')] + (['-O2'] if PGO == 'use' else [OPT]) if LTO else []   # c575: link-time code generation at the same level   # c409
    if LTO: log('linking with ThinLTO (code generation happens now, on all cores)')
    rc, out = run([CC] + objs + ltol + (['-fprofile-instr-generate'] if PGO == 'gen' else []) + ['-static', '-Wl,--stack,67108864', '-lm', '-lpthread', '-ld3d11', '-ldsound', '-ldxgi', '-ldxguid', '-luuid', '-lgdi32', '-luser32', '-Wl,-Map,' + os.path.join(OUTPUT, 'MW4x64.map'), '-o', exe])   # c393: map for the profiler RVAs
    if rc: log('LINK FAILED'); log(out[:6000]); return 1
    log('built', exe, os.path.getsize(exe), 'bytes')
    log('BUILD OK' + {'gen': ' (PGO training build)', 'use': ' (PGO optimised build)'}.get(PGO, ''))
    return 0
sys.exit(main())
