# Matches the bones each captured draw uploaded (VS b6) with the palettes the census read.
import json,sys,os,collections
census,capture=sys.argv[1:3]
c=json.load(open(census)); blob=open(census[:-5]+'.palettes','rb').read()
m=json.load(open(os.path.join(capture,'manifest.json')))
# 48-byte bone -> built frames (record index) and models holding it
where=collections.defaultdict(set)
zero=b'\0'*48
for i,f in enumerate(c['frames']):
    for p in f['palettes']:
        for b in range(p['bones']):
            o=p['offset']+b*48; k=blob[o:o+48]
            if k!=zero: where[k].add((i,p['object']))
span=[f['capture_frame'] for f in c['frames']]
print('census frames',len(span),'palettes a frame',len(c['frames'][0]['palettes']),'capture_frame range',min(span),max(span))
frames=collections.defaultdict(list)
for i,f in enumerate(c['frames']): frames[f['capture_frame']].append(i)
roles=[r for r in m['readbacks'] if r.get('role')=='vs_b6']
print('b6 readbacks',len(roles)); print({k:v for k,v in roles[0].items() if k!='rows'})
result=collections.Counter(); prev=collections.Counter(); miss=collections.Counter(); ambiguous=0
serial={r['serial']:r for r in m['recordings']} if m['recordings'] and 'serial' in m['recordings'][0] else {}
for r in roles:
    data=open(os.path.join(capture,r['file']),'rb').read()
    ev=None
    rec=serial.get(r.get('recording'))
    ev=rec['events'][r['event']] if rec else {}
    k=ev.get('recorded_frame',r.get('frame'))
    for half,out in ((0,result),(1536,prev)):
        bones=[data[half+b*48:half+b*48+48] for b in range(32)]
        used=[b for b in bones if b!=zero]
        hits=[where.get(b) for b in used]
        if not used: out['empty']+=1; continue
        # A mesh fills only the bones its group has; the rest of the buffer keeps an earlier draw's.
        common=hits[0] or set(); count=0
        for h in hits:
            step=common & (h or set())
            if not step: break
            common=step; count+=1
        if not count: out['first bone not found']+=1; continue
        lags=sorted({k-c['frames'][i]['capture_frame'] for i,_ in common})
        out[('intervals from build to recording',tuple(lags) if len(lags)<4 else 'still','models',len({o for _,o in common}))]+=1
print('current half: (bones found, Present intervals from build to recording)'); [print('  ',a,b) for a,b in result.most_common(14)]
print('previous half'); [print('  ',a,b) for a,b in prev.most_common(14)]
