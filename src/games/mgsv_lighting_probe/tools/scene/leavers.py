# Models that leave the list when only the camera turns, and whether a brush placement stands where they were.
import json,sys,collections,math
area=sys.argv[1]; P=json.load(open(f'data/{area}-placements.json'))
yaws=[json.load(open(f'data/{f}'))['detail']['models'] for f in sys.argv[2:]]
key=lambda m:(m['file'],*[round(x,1) for x in m['world'][12:15]])
seen=[{key(m):m for m in y} for y in yaws]; every=set().union(*seen); steady=set.intersection(*map(set,seen)); leave=[k for k in every if k not in steady]
grid=collections.defaultdict(list)
for x,y,z,r in P: grid[(round(x),round(z))].append((x,y,z))
def placed(k): return any(math.dist(p,k[1:])<.6 for i in(-1,0,1) for j in(-1,0,1) for p in grid.get((round(k[1])+i,round(k[3])+j),[]))
a=[k for k in leave if placed(k)]; b=[k for k in leave if not placed(k)]
print(area,'models seen',len(every),'always listed',len(steady),'come and go',len(leave),'at a placement',len(a),'elsewhere',len(b))
print('  elsewhere by file',collections.Counter(k[0] for k in b).most_common(12))
hit=sum(1 for x,y,z,r in P if any(math.dist((x,y,z),k[1:])<.6 for k in every if abs(k[1]-x)<1)); print('  placements',len(P),'that had a model in some view',hit)
ok=[k for k in every if placed(k)]; print('  tree files',collections.Counter(k[0] for k in ok).most_common(12))
# Of the rest: the same object that merely moved, or one that really left.
objects=[{m['object']:m['file'] for m in y} for y in yaws]
moved=gone=0; left=collections.Counter()
for k in b:
    ids=[(i,m['object']) for i,s in enumerate(seen) if k in s for m in [s[k]]]
    if all(any(o.get(x)==k[0] for _,x in ids) for o in objects): moved+=1
    else: gone+=1; left[(k[0],tuple(round(v) for v in k[1:]))]+=1
print('  elsewhere: moved',moved,'left the list',gone,[(f,p) for (f,p),_ in left.most_common(10)])
