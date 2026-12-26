"""vis.py PKG LABEL...: opens each label to PKG (a //x:__pkg__ row, sorted in if the list is sorted)."""
import re,sys
pkg=sys.argv[1]
for lab in sys.argv[2:]:
    p,n=lab[2:].split(':'); f=p+'/BUILD.bazel'; t=open(f).read()
    m=re.search(r'\n    name = "%s",\n'%re.escape(n),t); assert m,lab
    e=t.index('\n)\n',m.end()) ; blk=t[m.start():e]
    if 'visibility:public' in blk or '"%s:__pkg__"'%pkg in blk: print('ok already',lab); continue
    v=re.search(r'( *)visibility = \[([^\]]*)\]',blk)
    if not v:
        print('NONE',lab,'default visibility?'); continue
    ind=v[1]; rows=re.findall(r'^\s*("//[^"]+",.*)$',v[2],re.M) or [x+',' for x in re.findall(r'"[^"]+"',v[2])]
    new='"%s:__pkg__",'%pkg
    s=rows==sorted(rows)
    if s: rows=sorted(rows+[new])
    else: rows.insert(next((i for i,r in enumerate(rows) if r>new),len(rows)),new)
    nb=blk[:v.start()]+ind+'visibility = [\n'+''.join(ind*2+r+'\n' for r in rows)+ind+']'+blk[v.end():]
    t=t[:m.start()]+nb+t[e:]; open(f,'w').write(t); print('added',lab)
