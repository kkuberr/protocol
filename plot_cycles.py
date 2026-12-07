"""python3 plot_cycles.py node0.csv --out cycles.png
Dependencies: numpy, matplotlib. All recorded cycles are included.
"""
import argparse
from array import array
import csv
import json
from pathlib import Path
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.ticker import FuncFormatter

p = argparse.ArgumentParser()
p.add_argument('csv')
p.add_argument('--out', default='cycles.png')
a = p.parse_args()
cycles, durations = array('q'), array('d')
failed_x, failed_y = [], []
with open(a.csv, newline='', encoding='utf-8-sig') as f:
    for r in csv.DictReader(f):
        if r['node'] != '0':
            raise ValueError('Expected node 0 full-cycle measurements')
        c, t = int(r['cycle']), float(r['global_us'])
        if not np.isfinite(t) or t < 0:
            raise ValueError(f'Invalid time at cycle {c}')
        cycles.append(c)
        durations.append(t)
        if r['status'] != 'ok':
            failed_x.append(c)
            failed_y.append(t)
x, y = np.asarray(cycles), np.asarray(durations)
if not len(x):
    raise ValueError('Empty CSV')
if np.any(np.diff(x) != 1):
    raise ValueError('Cycle numbers contain gaps or duplicates')
over = y > 200
summary = dict(recorded_cycles=len(x), first_cycle=int(x[0]), last_cycle=int(x[-1]),
               failed_cycles=len(failed_x), over_200_us=int(over.sum()),
               min_us=float(y.min()), avg_us=float(y.mean()),
               p99_us=float(np.percentile(y, 99)), max_us=float(y.max()),
               max_cycle=int(x[y.argmax()]), excluded_cycles=0)
fig, ax = plt.subplots(figsize=(16, 6))
ax.plot(x, y, color='#356da8', linewidth=.45, rasterized=True, label='Время полного круга')
ax.axhline(200, color='#c43c39', linestyle='--', linewidth=1.4, label='Предел 200 мкс')
if failed_x:
    ax.scatter(failed_x, failed_y, color='black', marker='x', s=35, zorder=4, label='Незавершённый цикл')
ax.set(xlabel='Номер цикла', ylabel='Время полного круга, мкс',
       title=f'К0 — время по циклам: {len(x):,} измерений, без исключения прогрева'.replace(',', ' '))
ax.set_ylim(bottom=0)
ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f'{int(v):,}'.replace(',', ' ')))
ax.grid(alpha=.2)
ax.legend(loc='upper right')
fig.text(.07, .015,
         f'Среднее: {y.mean():.3f} мкс   |   Максимум: {y.max():.3f} мкс   |   '
         f'>200 мкс: {over.sum():,}   |   Ошибки: {len(failed_x)}'.replace(',', ' '), fontsize=10)
fig.tight_layout(rect=(0, .045, 1, 1))
fig.savefig(a.out, dpi=180)
Path(a.out).with_suffix('.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2))
print(json.dumps(summary, ensure_ascii=False, indent=2))
