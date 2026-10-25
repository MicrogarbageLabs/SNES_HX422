"""run-negative.py -- negative controls for the mode 7 unit's golden model.

Each mutant breaks one rule in a copy of the model; m7_test.c must FAIL on
every one. Run with MSYS2's Python and gcc on PATH and a space-free TMP:

  $env:TMP=$env:TEMP='C:\\mgtmp'; $env:PATH="C:\\msys64\\mingw64\\bin;$env:PATH"
  C:\\msys64\\mingw64\\bin\\python3.14.exe fpga/cores/m7/ref/run-negative.py

Public domain (CC0). No warranty.
"""
import io, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

MUTANTS = [
    ('m7_ref.c', '131072, 77376, 40884', '131072, 77476, 40884', 'an atan table entry off'),
    ('m7_ref.c', 'if (z > 16384 || z < -16384) {', 'if (0) {', 'sincos without the half turn'),
    ('m7_ref.c', 'while ((m << sh) < (1 << 27)) ++sh;', ';', 'atan2 not normalised'),
    ('m7_ref.c', 'if (x < 0) { x = -x; y = -y; off = 32768; }', 'if (x < 0) { x = -x; y = -y; }', 'atan2 loses the left half'),
    ('m7_ref.c', '*mag = (uint32_t)m7_rnd((int64_t)X * M7_CORDIC_K16, 16 + sh);',
                 '*mag = (uint32_t)m7_rnd((int64_t)X * 65536, 16 + sh);', 'magnitude without the CORDIC gain'),
    ('m7_ref.c', '*s = ((int64_t)cam->z << 28) / den;', '*s = ((int64_t)cam->z << 27) / den;', 'texels per pixel halved'),
    ('m7_ref.c', 'const int64_t fcv = (int64_t)cam->focal * t->cp - (int64_t)v * t->sp;',
                 'const int64_t fcv = (int64_t)cam->focal * t->cp + (int64_t)v * t->sp;', 'forward distance tilts the wrong way'),
    ('m7_ref.c', 't->a[L] = clamp16(m7_rnd(s * g.cy, 24));', 't->a[L] = clamp16(m7_rnd(s * g.sy, 24));', 'A from the sine'),
    ('m7_ref.c', 't->b[L] = clamp16(m7_rdiv(F * g.sy + (fx << 20), tt));', 't->b[L] = clamp16(m7_rdiv(F * g.sy, tt));',
                 'the camera fraction dropped from B'),
    ('m7_ref.c', 'const int64_t tt = ((int64_t)(M7_YB + L) - 256) << 16;', 'const int64_t tt = ((int64_t)L - 256) << 16;',
                 'the PPU line counter base ignored'),
    ('m7_ref.c', 'if (*F > ((int64_t)cam->far << 8)) return 0;', ';', 'the far clip ignored'),
    ('m7_ref.c', 'if (*s >= ((int64_t)128 << 16)) return 0;', ';', 'rows past 128 texels a pixel drawn'),
    ('m7_ref.c', 'h[base + 225] = 0xF0;', 'h[base + 225] = 0x70;', 'the second HDMA block not repeat mode'),
    ('m7_ref.c', 't->floor_line = (uint16_t)L;', 't->floor_line = (uint16_t)(L + 1);', 'floor line one late'),
    ('m7_ref.c', 't->vofs = (int16_t)(t->m7y - 256);', 't->vofs = (int16_t)(t->m7y - 255);', 'M7VOFS off by one'),
    ('m7_ref.c', 'const int64_t zc = m7_rnd(w8 * g.cp - dz8 * g.sp, 16);',
                 'const int64_t zc = m7_rnd(w8 * g.cp + dz8 * g.sp, 16);', 'projected depth tilts the wrong way'),
    ('m7_ref.c', 'if (zc < M7_NEAR) continue;', 'if (zc <= 0) continue;', 'points under a texel deep in front'),
    ('m7_ref.c', 'o->sy >= 0 && o->sy < M7_LINES', 'o->sy >= 0 && o->sy < 256', 'visible below the screen'),
    ('m7_ref.c', 'cam->yaw = m7_atan2(dx, -dy, &r);', 'cam->yaw = m7_atan2(-dy, dx, &r);', 'point_at yaw a quarter off'),
    ('m7_ref.c', 'if (dx == 0 && dy == 0) {', 'if (0) {', 'point_at straight down loses the yaw'),
    ('m7_ref.c', 'const int64_t us = ((int64_t)(sx - 128) * s) >> 8;', 'const int64_t us = ((int64_t)(sx - 127) * s) >> 8;',
                 'pick off a column'),
    ('m7_ref.c', 'const int64_t q = (int64_t)((un + ud / 2) / ud);', 'const int64_t q = (int64_t)(un / ud);',
                 'rdiv truncates'),
]

def main():
    caught = 0
    work = tempfile.mkdtemp(prefix='m7neg')
    try:
        for f, old, new, name in MUTANTS:
            d = os.path.join(work, 'm')
            shutil.rmtree(d, ignore_errors=True)
            shutil.copytree(HERE, d, ignore=shutil.ignore_patterns('*.exe'))
            p = os.path.join(d, f)
            s = io.open(p, encoding='utf-8').read()
            if s.count(old) != 1:
                print('NO MATCH  ' + name)
                continue
            io.open(p, 'w', encoding='utf-8', newline='').write(s.replace(old, new))
            exe = os.path.join(d, 't.exe')
            b = subprocess.run(['gcc', '-O2', '-I', d, os.path.join(d, 'm7_test.c'), os.path.join(d, 'm7_ref.c'),
                                '-lm', '-o', exe], capture_output=True, text=True)
            if b.returncode:
                print('NO BUILD  ' + name)
                continue
            r = subprocess.run([exe], capture_output=True, text=True)
            lines = r.stdout.strip().splitlines()
            ok = r.returncode != 0 and (not lines or 'PASS' not in lines[-1])   # a crash counts too
            caught += ok
            print(('caught    ' if ok else 'MISSED    ') + name)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print('%d of %d mutants caught' % (caught, len(MUTANTS)))
    if caught == len(MUTANTS):
        print('NEGATIVE PASS')
        return 0
    print('NEGATIVE FAIL')
    return 1

if __name__ == '__main__':
    sys.exit(main())
