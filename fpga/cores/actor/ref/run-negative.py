"""run-negative.py -- negative controls for the actor engine's golden model.

Each mutant breaks one rule in a copy of the model; actor_test.c must FAIL
on every one. Run with MSYS2's Python and gcc on PATH and a space-free TMP:

  $env:TMP=$env:TEMP='C:\\mgtmp'; $env:PATH="C:\\msys64\\mingw64\\bin;$env:PATH"
  C:\\msys64\\mingw64\\bin\\python3.14.exe fpga/cores/actor/ref/run-negative.py

Two mutants are left out because they can't change any output:
  - inclusive x edges in the sweep: boxes that only touch share no
    pixels, so the AND is zero either way;
  - sweeping actors whose mask is 0: they fail the layer filter anyway.

Public domain (CC0). No warranty.
"""
import io, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COLL = os.path.join(HERE, '..', '..', 'collider', 'ref')

MUTANTS = [
    ('actor_ref.c', 'a->key      = shuffle ? (int)st->rng : gy;', 'a->key      = shuffle ? (int)st->rng : a->spr_y;', 'sort key = sprite top, not feet'),
    ('actor_ref.c', 'a->key      = shuffle ? (int)st->rng : gy;', 'a->key      = gy;', 'shuffle sorts by depth'),
    ('actor_ref.c', 'st->rng = xs16(st->rng);', 'if (e[7] & HX_AE_F_ACTIVE) st->rng = xs16(st->rng);', 'random numbers only for active slots'),
    ('actor_ref.c', 'shuffle ? (unsigned)d[i].key :', '0 ? (unsigned)d[i].key :', 'shuffle leaves out by stamps'),
    ('actor_ref.c', '(e[7] & HX_AE_F_LOCKED) != 0', '0', 'locked ignored'),
    ('actor_ref.c', 'a->locked   = direct ||', 'a->locked   =', 'direct mode packs the entries'),
    ('actor_ref.c', 'L < HX_AE_LINES && !direct; ++L', 'L < HX_AE_LINES; ++L', 'direct mode leaves out'),
    ('actor_ref.c', 'const int direct  = (mode & HX_AE_OPT_DIRECT) != 0;', 'const int direct  = (mode == HX_AE_OPT_DIRECT);', 'mode 3 not direct'),
    ('actor_ref.c', 'if (kept[pos] && d[pos].locked) {', 'if (d[pos].locked) {', 'a locked actor not drawn keeps its entry'),
    ('actor_ref.c', 'if (d->key    != e->key)    return d->key > e->key;',
                    'if (d->key    != e->key)    return d->key < e->key;', 'higher on screen drawn in front'),
    ('actor_ref.c', 'return di < ei;', 'return di > ei;', 'ties to the higher slot'),
    ('actor_ref.c', 'const unsigned L = (unsigned)(d->spr_y + (int)r) & 255u;',
                    'const unsigned L = (unsigned)(d->spr_y + (int)r);', 'line count ignores the wrap'),
    ('actor_ref.c', 'o[1] = (uint8_t)((a->spr_y - 1) & 0xFF);', 'o[1] = (uint8_t)(a->spr_y & 0xFF);', 'OAM y without the -1'),
    ('actor_ref.c', 'if (k != (unsigned)best && !(d[best].fgroup && d[k].fgroup == d[best].fgroup)) continue;',
                    'if (k != (unsigned)best) continue;', 'flicker group not left out together'),
    ('actor_ref.c', 'if (d[i].pinned || (d[i].fgroup && gpinned[d[i].fgroup])) continue;',
                    'if (d[i].pinned) continue;', 'a group with a pinned member can be left out'),
    ('actor_ref.c', 'st->stamp[k] = st->drops++;', 'st->stamp[k] = st->drops; st->drops += (k == (unsigned)best);',
                    'coarse stamps (ties within a frame)'),
    ('actor_ref.c', 'while (spr[L] > HX_AE_LINE_SPRITES || sliv[L] > HX_AE_LINE_SLIVERS) {',
                    'while (spr[L] > HX_AE_LINE_SPRITES || sliv[L] > HX_AE_LINE_SLIVERS + 8) {', 'sliver limit 42'),
    ('actor_ref.c', 'if (!(a->spr_x > -(int)a->w', 'if (!(a->spr_x >= -(int)a->w', 'sprite just off the left drawn'),
    ('actor_ref.c', 'if (!(e[7] & HX_AE_F_ACTIVE) || (e[7] & HX_AE_F_HIDDEN)) continue;',
                    'if (!(e[7] & HX_AE_F_ACTIVE)) continue;', 'hidden actors drawn'),
    ('actor_sweep.c', 'if (hit[i][j]) continue;', ';', 'sweep reports a pair on every row'),
    ('actor_sweep.c', 'if (b->w < 64u) v &= ~0ull << (64u - b->w);', ';', 'mask padding bits not cleared'),
    ('actor_sweep.c', 'b[i].y + (int)b[i].h <= L) {', 'b[i].y + (int)b[i].h < L) {', 'actor retired one row late'),
]

def main():
    caught = 0
    work = tempfile.mkdtemp(prefix='aeneg')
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
            b = subprocess.run(['gcc', '-O2', '-I', d, '-I', COLL,
                                os.path.join(d, 'actor_test.c'), os.path.join(d, 'actor_ref.c'),
                                os.path.join(d, 'actor_sweep.c'), os.path.join(COLL, 'hx421_mask.c'),
                                os.path.join(COLL, 'collide_ref.c'), '-o', exe],
                               capture_output=True, text=True)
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
