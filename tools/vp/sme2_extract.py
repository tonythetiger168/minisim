# sme2_extract.py SAIL JSON: the decode clauses (patterns, fields, decode function, feature checks) of a Sail file
import re,sys,json
src=open(sys.argv[1]).read()
# decode function -> feature checks
feat={}
for m in re.finditer(r'function (decode_\w+) \(([^)]*)\) = \{(.*?)\n\}\n', src, re.S):
    body=m.group(3)
    f=re.findall(r'not_bool\((Have\w+)\(\)\)', body)
    feat[m.group(1)]=f
out=[]
for m in re.finditer(r'function clause __DecodeA64_(\w+) \(\(pc, \(\[([^\]]*)\] as __opcode\)\)( if SEE < (\d+))?\) = \{(.*?)\n\}', src, re.S):
    grp,bits,_,see,body=m.groups()
    b=[x.strip() for x in bits.split(',')]
    assert len(b)==32
    mask=val=0
    for k,x in enumerate(b):
        bit=31-k
        if x=='bitone': mask|=1<<bit; val|=1<<bit
        elif x=='bitzero': mask|=1<<bit
    fields=re.findall(r'let (\w+) = Slice\(__opcode, (\d+), (\d+)\)', body)
    d=re.search(r'(decode_\w+)\(', body)
    dn=d.group(1) if d else '?'
    extra=re.findall(r'if \((.*?)\) then', body)
    out.append(dict(grp=grp,mask=mask,val=val,see=int(see or 0),fields=fields,dec=dn,feat=feat.get(dn,[])))
json.dump(out,open(sys.argv[2],'w'))
print(len(out))
import collections
print(collections.Counter(tuple(o['feat']) for o in out).most_common(30))
