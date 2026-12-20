from copy import deepcopy
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from marble_epss_pairs import group, pair
if not __debug__:
    raise RuntimeError('checks require assertions')


def row(n):
    return dict(marble_thermal_info=[2,n],marble_motion_stats=[0]*11,
                marble_prime_activity=[n,100,10,0,128,20,0,1536000,1,787200,n,0],
                marble_thermal_cpu=[0]*4+[1209600,787200,0,1209600,1536000],
                marble_epss_observer=[0]*8+[2832,5,5,5,0,0,0,63,2832,0,0,0,0,0,0,80])


r=row(1)
assert pair(r)==(5,1209600,1209600,0,787200,1536000)
assert group([r,r,row(3),row(2)])[0]['samples']==2
for name,changes in [('thermal_info',[(0,1),(1,2)]),('motion_stats',[(10,1)]),
                     ('prime_activity',[(0,2),(6,1),(7,787200),(8,0),(9,0),(10,2)]),
                     ('epss_observer',[(8,1),(9,2),(10,2),(11,2),(15,64),(16,1),(18,1),
                                       (19,1),(23,0xffffffff)]),
                     ('thermal_cpu',[(4,0),(5,1),(7,0),(8,0)])]:
    for i,v in changes:
        bad=deepcopy(r)
        bad['marble_'+name][i]=v
        assert pair(bad) is None,(name,i)
print('PASS Gold and Prime same worker, both panel flags, repeated states, vote mirrors and deduplication')
