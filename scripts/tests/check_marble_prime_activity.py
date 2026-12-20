from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from marble_prime_activity import decode

if not __debug__:
    raise RuntimeError('checks require assertions')


def row(i, screen=1):
    return {'marble_prime_activity':[i,100*i,90*i,2*i,0,95*i,0,1536000,screen,787200,i,1]}


s = decode([row(1,0),row(2,0),row(3),row(4),row(4),row(6)])
assert s['groups']['screen_on']['intervals']==1 and s['duplicates']==1
g = s['groups']['screen_off']
assert g['intervals']==2 and g['ticks']==300 and g['idle_exits']==6
assert (g['active_pct'],g['floor_pct'],g['idle_pct_above_both'])==(10,95,90)
assert g['above_request_idle_endpoints']==2
for i,v in [(0,0),(1,90),(2,60),(2,195),(3,1),(4,1),(5,196),(6,40),(7,0),(8,2),(9,0),(10,1)]:
    bad = row(2)
    bad['marble_prime_activity'][i] = v
    try:
        decode([row(1),bad])
    except ValueError:
        continue
    raise AssertionError(i)
try:
    decode([row(2),row(1),row(3,0)])
except ValueError:
    pass
else:
    raise AssertionError('time reversal')
print('PASS CPU7 weighted idle/floor residency, duplicate, torn, reversed and mixed-screen samples')

extended = [row(1), row(2), row(3)]
for i,x in enumerate(extended):
    x['marble_prime_activity'][4] = 128
    x['marble_prime_activity'] += [(i+1)*100,50,1,0,14,20+i]
s = decode(extended)
assert s['maximum_age_periods']==6 and s['active_floor_over_four_periods']==1
assert s['decisions'][-1]['identical']==22
print('PASS decision age and active floor records')

extended[-1]['marble_dvfs_recheck']=[40,2,8,2,640,3,0,16]
s = decode(extended)
assert s['recheck']['max_age_periods']==40 and s['recheck']['prime_row_changes']==3
extended[-1]['marble_dvfs_recheck'][2]=39
assert 'recheck' not in decode(extended)
print('PASS recheck counters reject inconsistent samples')
