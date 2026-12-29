#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Do a recording's video memory writes have to split the main picture's draws?
python3 -I list_writes.py FRAME.gep...

PPSSPP's recorder uploads a texture again for each use. A write matters only if
it changes bytes; one that does and touches what the draw before it read would
need a split. Memory the GE itself draws is not followed here (the converter
already leaves writes over it out)."""
import struct,sys,collections
for n in sys.argv[1:]:
    d=open(n,'rb').read()
    h=struct.unpack_from('<8I',d); mem=h[1]; words=h[3]; nw,nb,disp=h[4],h[5],h[6]
    L=struct.unpack_from(f'<{words}I',d,32)
    W=[struct.unpack_from('<6I',d,32+mem+24*i) for i in range(nw)]
    B=d[32+mem+24*nw:]; assert len(B)>=nb
    v=bytearray(1<<21); known=bytearray(1<<21)
    wi=0; reg=[0]*256
    st=collections.Counter(); target=disp&0x1ffff0
    bpp={0:16,1:16,2:16,3:32,4:4,5:8,6:16,7:32,8:4,9:8,10:8}
    since=None # (changed ranges since last main draw)
    pend=[]; bounds=0; needed=0; prev=None
    def reads():
        out=[]
        if reg[0x1e]&1:
            for l in range((reg[0xc2]>>16&7)+1):
                a=(reg[0xa0+l]&0xffffff)|((reg[0xa8+l]>>16&15)<<24)
                if a>>24!=4: continue
                f=reg[0xc3]&15; hh=1<<(reg[0xb8+l]>>8&15); bw=max(reg[0xa8+l]&0x7ff,1<<(reg[0xb8+l]&15))
                out.append((a&0x1fffff,(bw*bpp.get(f,8)*hh+7)//8,'tex'))
            c=(reg[0xb0]&0xffffff)|((reg[0xb1]>>16&15)<<24)
            if (reg[0xc3]&15) in(4,5,6,7) and c>>24==4: out.append((c&0x1fffff,(reg[0xc4]&63)*32,'clut'))
        return out
    for i in range(words):
        while wi<nw and W[wi][0]//4<=i:
            at,to,size,pitch,rows,fr=W[wi]; wi+=1; st['writes']+=1; ch=False
            for y in range(rows):
                a=(to&0x1fffff)+y*pitch; s=B[fr+y*pitch:fr+y*pitch+size]
                if bytes(v[a:a+size])!=s:
                    if any(known[a:a+size]) and bytes(known[a:a+size])==b'\1'*size: ch=True; pend.append((a,size))
                    else: st['first_seen_rows']+=1; pend.append((a,size))
                v[a:a+size]=s; known[a:a+size]=b'\1'*size
            st['changed' if ch else 'same_or_first']+=1
            bounds=1
        w=L[i]; op=w>>24; reg[op]=w&0xffffff
        if op==4 and w&0xffff and (reg[0x9c]&0x1ffff0)==target:
            st['main_prims']+=1
            if bounds:
                st['main_prims_after_a_write']+=1
                R=(prev or [])
                hit=[k for a,s,k in R for p,q in pend if a<p+q and p<a+s]
                if hit: st['touches_prev_draws_texture_or_palette']+=1
                if any(p<target+512*272*4 and target<p+q for p,q in pend): st['touches_target']+=1
                bounds=0; pend=[]
            prev=reads()
    st['writes_left']=nw-wi
    print(n,hex(disp),dict(st))
    print('   sizes',collections.Counter((w[2],w[4]) for w in W).most_common(4),'at span',W[0][0],W[-1][0],words)
