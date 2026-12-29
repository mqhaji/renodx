"""ember_uses.py: self-lit materials with a warm tint whose texture is neither a flame nor a lamp's flare: embers, sparks and hot fragments. Green over red of the tint tells how hot the authors meant them."""
import json, re, collections, sys
import classify
Y=lambda c:.2126*c[0]+.7152*c[1]+.0722*c[2]
rows=[r for r in classify.R if r['material'] in ('FxDynamicLuminanceMaterialNode','FxConstantMaterialNode') and classify.burns(r,True)=='texture' and r['tint'] and 0<r['tint'][0]<=1.01 and r['tint'][0]>=3*r['tint'][2]]
g=collections.defaultdict(list)
for r in rows: g[r['texture'][0]].append(r)
for t,v in sorted(g.items(),key=lambda x:-len(x[1])):
    gr=sorted(r['tint'][1]/r['tint'][0] for r in v); fx=collections.Counter(re.match('[a-z]+',r['effect'])[0][:6] for r in v)
    print(f"{t:34s} {len(v):3d} G/R {gr[0]:.2f} {gr[len(gr)//2]:.2f} {gr[-1]:.2f} light {sorted({round(r['light'],1) for r in v})[:7]} add {sum(bool(r['blend']) for r in v)} {dict(fx.most_common(8))}")
