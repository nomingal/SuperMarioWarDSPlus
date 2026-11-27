#!/usr/bin/env python3
"""Generate a random button script for smwhost (monkey testing)."""
import random, sys
seed, frames = int(sys.argv[1]), int(sys.argv[2])
r = random.Random(seed)
keys = ['A'] * 8 + ['UP', 'DOWN', 'LEFT', 'RIGHT'] * 4 + ['B'] * 2 + ['START', 'SELECT', 'X', 'Y', 'L', 'R', 'A+RIGHT', 'A+LEFT', 'B+RIGHT']
out = ['run 220', 'press A 3', 'run 60']
t = 280
while t < frames:
    k = r.choice(keys)
    hold = r.randint(2, 12)
    gap = r.choice([3, 5, 10, 20, 40, 90])
    out.append('press %s %d' % (k, hold))
    out.append('run %d' % gap)
    t += hold + gap
    if r.random() < 0.01:
        out.append('mem')
    if len(sys.argv) > 3 and t // 1200 != (t - hold - gap) // 1200:
        out.append('shot %s/m%d_%d.ppm' % (sys.argv[3], seed, t))
out.append('quit')
print('\n'.join(out))
