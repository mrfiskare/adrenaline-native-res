/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "texconv.h"
#include <limits.h>
#include <stddef.h>
#include <string.h>
#if defined(KZ_TEX_NEON)
#include <arm_neon.h>
#endif

static uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }
static uint32_t ceildiv(uint32_t x, uint32_t d) { return x / d + (x % d != 0); }
static int good(const KzTexLevel *t) {
    if (!t || !t->w || !t->h || t->swizzled > 1 || t->expand_clut4 > 1) return KZ_TEX_ARGUMENT;
    if (t->format > KZ_TEX_DXT5) return KZ_TEX_FORMAT;
    if (t->shift > 31 && (t->format == KZ_TEX_CLUT16 || t->format == KZ_TEX_CLUT32)) return KZ_TEX_ARGUMENT;
    return 0;
}
static uint32_t bits(uint8_t fmt) {
    static const uint8_t table[] = {16,16,16,32,4,8,16,32,4,8,8};
    return table[fmt];
}
static uint32_t src_row(const KzTexLevel *t) {
    uint32_t n = (t->buffer_width ? t->buffer_width : t->w) * bits(t->format) / 8;
    return t->swizzled ? max32(n, 16) : n;
}
static uint32_t block_cols(const KzTexLevel *t) {
    return max32(1, (t->buffer_width ? (uint32_t)t->buffer_width : 128 / bits(t->format)) / 4);
}
static uint64_t extent(const KzTexLevel *t) {
    if (t->format >= KZ_TEX_DXT1) {
        uint32_t pitch = block_cols(t), cols = ceildiv(t->w,4);
        return ((uint64_t)pitch * ceildiv(t->h,4) + (cols > pitch ? cols-pitch : 0)) *
            (t->format == KZ_TEX_DXT1 ? 8u : 16u);
    }
    return (uint64_t)src_row(t) * (t->swizzled ? ceildiv(t->h,8)*8 : t->h);
}
int kz_tex_source_bytes(const KzTexLevel *t) {
    int rc = good(t); if (rc) return rc;
    uint64_t n = extent(t);
    return n > INT_MAX ? KZ_TEX_SIZE : (int)n;
}
int kz_tex_row_bytes(const KzTexLevel *t) {
    int rc = good(t); if (rc) return rc;
    unsigned f = t->format;
    if (f >= KZ_TEX_DXT1) return (int)t->w * 4;
    if (f >= KZ_TEX_CLUT4) return f == KZ_TEX_CLUT4 && !t->expand_clut4 ? (int)ceildiv(t->w,2) : t->w;
    return (int)(t->w * bits((uint8_t)f) / 8);
}

/* Fixed-size loads use memcpy for aliasing and unaligned correctness. Target
 * ABI is little-endian. Bulk kernels peel to the load's preferred alignment. */
static uint32_t load16(const uint8_t *p) { uint16_t v; memcpy(&v,p,2); return v; }
static uint32_t load32(const uint8_t *p) { uint32_t v; memcpy(&v,p,4); return v; }
static uint64_t load64(const uint8_t *p) { uint64_t v; memcpy(&v,p,8); return v; }
static void put32(uint8_t *p,uint32_t v) { memcpy(p,&v,4); }
static int overlap(const void *a,uint32_t n,const void *b,uint32_t m) {
    uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    return n && m && (x <= y ? y-x < n : x-y < m);
}
static uint32_t available(uint64_t at,uint32_t total,uint32_t want) {
    return at < total ? min32(total-(uint32_t)at,want) : 0;
}

static void copy_complete(uint8_t *d,const uint8_t *s,uint32_t n) {
#ifdef KZ_TEX_NEON
    while (n && ((uintptr_t)s & 15u)) { *d++=*s++; --n; }
    while (n >= 16) { vst1q_u8(d,vld1q_u8(s)); s+=16;d+=16;n-=16; }
#else
    while (n && ((uintptr_t)s & 3u)) { *d++=*s++; --n; }
    while (n >= 4) { put32(d,load32(s));s+=4;d+=4;n-=4; }
#endif
    while (n--) *d++=*s++;
}
static void copy_part(uint8_t *d,const uint8_t *s,uint32_t cap,uint64_t at,uint32_t n) {
    uint32_t k=available(at,cap,n);
    if (k) copy_complete(d,s+(size_t)at,k);
    if (n>k) memset(d+k,0,n-k);
}
static void expand4(uint8_t *d,const uint8_t *s,uint32_t have,uint32_t pixels) {
    uint32_t pairs=min32(have,pixels/2), n=pairs;
#ifdef KZ_TEX_NEON
    while (n && ((uintptr_t)s & 7u)) { unsigned v=*s++; *d++=v&15;*d++=v>>4;--n; }
    const uint8x8_t mask=vdup_n_u8(15);
    while (n>=8) {
        uint8x8_t v=vld1_u8(s);
        uint8x8x2_t z=vzip_u8(vand_u8(v,mask),vshr_n_u8(v,4));
        vst1q_u8(d,vcombine_u8(z.val[0],z.val[1]));
        n-=8;s+=8;d+=16;
    }
#else
    while (n && ((uintptr_t)s & 3u)) { unsigned v=*s++; *d++=v&15;*d++=v>>4;--n; }
    while (n>=4) {
        uint32_t v=load32(s);
        uint32_t p=v&0xffffu;
        uint32_t q=v>>16;
        put32(d, (p&15u) | (p&0xf0u)<<4 | (p&0xf00u)<<8 | (p&0xf000u)<<12);
        put32(d+4, (q&15u) | (q&0xf0u)<<4 | (q&0xf00u)<<8 | (q&0xf000u)<<12);
        n-=4;s+=4;d+=8;
    }
#endif
    while (n--) { unsigned v=*s++;*d++=v&15;*d++=v>>4; }
    uint32_t left=pixels-2*pairs;
    if (left==1 && have>pairs) *d=*s&15u;
    else if (left) memset(d,0,left);
}

static void wide_indices(uint8_t *d,const uint8_t *s,uint32_t have,uint32_t n,
                         unsigned width,unsigned shift,uint8_t mask) {
#ifdef KZ_TEX_NEON
    if (width==2) {
        const int16x8_t sh=vdupq_n_s16(-(int16_t)(shift>16?16:shift));
        const uint8x8_t mv=vdup_n_u8(mask);
        while (n>=8 && have>=16 && !((uintptr_t)s & 15u)) {
            uint16x8_t x=vreinterpretq_u16_u8(vld1q_u8(s));
            vst1_u8(d,vand_u8(vmovn_u16(vshlq_u16(x,sh)),mv));
            s+=16;d+=8;n-=8;have-=16;
        }
    } else {
        const int32x4_t sh=vdupq_n_s32(-(int32_t)shift);
        const uint8x8_t mv=vdup_n_u8(mask);
        while (n>=8 && have>=32 && !((uintptr_t)s & 15u)) {
            uint32x4_t a=vreinterpretq_u32_u8(vld1q_u8(s));
            uint32x4_t b=vreinterpretq_u32_u8(vld1q_u8(s+16));
            uint16x8_t q=vcombine_u16(vmovn_u32(vshlq_u32(a,sh)),vmovn_u32(vshlq_u32(b,sh)));
            vst1_u8(d,vand_u8(vmovn_u16(q),mv));
            s+=32;d+=8;n-=8;have-=32;
        }
    }
#endif
    while (n && have>=width) {
        uint32_t v=width==2?load16(s):load32(s);
        *d++=(uint8_t)((v>>shift)&mask);s+=width;have-=width;--n;
    }
    if (n && have) {
        uint32_t v=0;
        for (unsigned j=0;j<have;j++) v |= (uint32_t)s[j] << (8*j);
        *d++=(uint8_t)((v>>shift)&mask);--n;
    }
    if (n) memset(d,0,n);
}

static uint32_t rgb(unsigned a,unsigned b,unsigned c) { return a | b<<8 | c<<16; }
static uint32_t unpack_dxt(uint32_t u) { return rgb((u>>8)&248,(u>>3)&252,(u<<3)&248); }
static uint32_t mix(uint32_t a,uint32_t b,unsigned a_scale,unsigned b_scale,unsigned denom) {
    uint32_t out=0;
    for (unsigned x=0;x<24;x+=8) out |= ((((a>>x)&255)*a_scale + ((b>>x)&255)*b_scale)/denom)<<x;
    return out;
}
static void dxt_block(const KzTexLevel *t,const uint8_t *data,unsigned x,unsigned y,
                      unsigned first,unsigned last,uint8_t *dst,uint32_t pitch) {
    uint32_t a=load16(data+4),b=load16(data+6);
    uint32_t ca=unpack_dxt(a),cb=unpack_dxt(b), colors[4]={ca,cb,0,0};
    if(a>b) {colors[2]=mix(ca,cb,2,1,3);colors[3]=mix(ca,cb,1,2,3);}
    else colors[2]=mix(ca,cb,1,1,2);
    if(t->format==KZ_TEX_DXT1) {
        colors[0]|=0xff000000u;colors[1]|=0xff000000u;colors[2]|=0xff000000u;
        if(a>b) colors[3]|=0xff000000u;
    }
    uint32_t idx=load32(data);
    uint64_t idx_alpha=0;
    uint8_t al[8]={0};
    if(t->format==KZ_TEX_DXT5) {
        idx_alpha=load32(data+8)|((uint64_t)load16(data+12)<<32);
        unsigned p=data[14],q=data[15],d=p>q?7:5;
        al[0]=(uint8_t)p;al[1]=(uint8_t)q;
        for(unsigned n=1;n<d;n++) al[n+1]=(uint8_t)((p*((d-n)*256)/d+q*(n*256)/d+31)>>8);
        if(d==5) {al[6]=0;al[7]=255;}
    }
    for(unsigned r=first;r<last;r++) {
        uint32_t ci=idx>>(8*(r-y)), u=0;
        if(t->format==KZ_TEX_DXT3) u=load16(data+8+2*(r-y));
        if(t->format==KZ_TEX_DXT5) u=(uint32_t)(idx_alpha>>(12*(r-y)));
        uint8_t *d=dst+(size_t)r*pitch+x*4u;
        unsigned end=min32(4,t->w-x);
        for(unsigned k=0;k<end;k++,ci>>=2) {
            uint32_t rgba=colors[ci&3];
            if(t->format==KZ_TEX_DXT3) {rgba|=(u&15)<<28;u>>=4;}
            else if(t->format==KZ_TEX_DXT5) {rgba|=(uint32_t)al[u&7]<<24;u>>=3;}
            put32(d+4*k,rgba);
        }
    }
}

static void piece(const KzTexLevel *t,uint8_t *d,const uint8_t *s,uint32_t cap,
                  uint64_t at,uint32_t n,uint32_t pixels) {
    uint32_t have=available(at,cap,n);
    const uint8_t *p=have?s+(size_t)at:NULL;
    if(t->format==KZ_TEX_CLUT4&&t->expand_clut4) expand4(d,p,have,pixels);
    else if(t->format==KZ_TEX_CLUT16||t->format==KZ_TEX_CLUT32)
        wide_indices(d,p,have,pixels,t->format==KZ_TEX_CLUT16?2:4,t->shift,t->mask);
    else {
        if(have) copy_complete(d,p,have);
        if(n>have) memset(d+have,0,n-have);
        if(t->format==KZ_TEX_CLUT4 && (pixels&1)) d[n-1]&=15;
    }
}
static void tile_copy(uint8_t *out,const uint8_t *tile,unsigned pitch) {
    for(unsigned y=0;y<8;y++) {
        uint8_t *d=out+(size_t)y*pitch;const uint8_t *s=tile+16*y;
#ifdef KZ_TEX_NEON
        vst1q_u8(d,vld1q_u8(s));
#else
        put32(d,load32(s));put32(d+4,load32(s+4));
        put32(d+8,load32(s+8));put32(d+12,load32(s+12));
#endif
    }
}
static void tile_p4(uint8_t *out,const uint8_t *tile,unsigned pitch) {
    for(unsigned y=0;y<8;y++) {
        uint8_t *d=out+(size_t)y*pitch;const uint8_t *s=tile+16*y;
#ifdef KZ_TEX_NEON
        const uint8x8_t mask=vdup_n_u8(15);
        uint8x16_t a=vld1q_u8(s);
        uint8x8_t lo=vget_low_u8(a),hi=vget_high_u8(a);
        uint8x8x2_t l=vzip_u8(vand_u8(lo,mask),vshr_n_u8(lo,4));
        uint8x8x2_t h=vzip_u8(vand_u8(hi,mask),vshr_n_u8(hi,4));
        vst1q_u8(d,vcombine_u8(l.val[0],l.val[1]));
        vst1q_u8(d+16,vcombine_u8(h.val[0],h.val[1]));
#else
        expand4(d,s,16,32);
#endif
    }
}
static void tile_index(uint8_t *out,const uint8_t *tile,unsigned pitch,unsigned shift,uint8_t mask,unsigned fmt) {
    if(fmt==KZ_TEX_CLUT16) {
#ifdef KZ_TEX_NEON
        const int16x8_t sh=vdupq_n_s16(-(int16_t)(shift>16?16:shift));
        const uint8x8_t m=vdup_n_u8(mask);
#endif
        for(unsigned y=0;y<8;y++) {
            uint8_t *d=out+(size_t)y*pitch;const uint8_t *s=tile+16*y;
#ifdef KZ_TEX_NEON
            const uint16x8_t v=vreinterpretq_u16_u8(vld1q_u8(s));
            vst1_u8(d,vand_u8(vmovn_u16(vshlq_u16(v,sh)),m));
#else
            wide_indices(d,s,16,8,2,shift,mask);
#endif
        }
    } else {
#ifdef KZ_TEX_NEON
        const int32x4_t sh=vdupq_n_s32(-(int32_t)shift);
        const uint8x8_t m=vdup_n_u8(mask);
#endif
        for(unsigned y=0;y<8;y++) {
            uint8_t *d=out+(size_t)y*pitch;const uint8_t *s=tile+16*y;
#ifdef KZ_TEX_NEON
            const uint32x4_t v=vreinterpretq_u32_u8(vld1q_u8(s));
            const uint16x4_t q=vmovn_u32(vshlq_u32(v,sh));
            uint8x8_t g=vand_u8(vmovn_u16(vcombine_u16(q,q)),m);
            put32(d,vget_lane_u32(vreinterpret_u32_u8(g),0));
#else
            wide_indices(d,s,16,4,4,shift,mask);
#endif
        }
    }
}
int kz_tex_level(const KzTexLevel *t,const void *src,uint32_t src_bytes,void *dst,uint32_t dst_pitch) {
    int r=kz_tex_row_bytes(t);if(r<0)return r;
    uint32_t end=(uint32_t)t->first_row+t->row_count;
    if(end>t->h)return KZ_TEX_RANGE;
    if(dst_pitch<(uint32_t)r)return KZ_TEX_SIZE;
    uint64_t total=(uint64_t)t->h*dst_pitch;
    if(total>INT_MAX)return KZ_TEX_SIZE;
    if(!dst)return (int)total;
    if(t->dst_bytes<total)return KZ_TEX_SIZE;
    if(src_bytes&&!src)return KZ_TEX_ARGUMENT;
    if(overlap(src,src_bytes,dst,(uint32_t)total)||overlap(t,sizeof *t,dst,(uint32_t)total))return KZ_TEX_OVERLAP;
    if(!t->row_count)return (int)total;
    uint8_t *d=dst;
    const uint8_t *s=src;
    uint32_t cap=src_bytes;
    uint64_t ext=extent(t);
    if (ext<cap) cap=(uint32_t)ext;
    if(t->format>=KZ_TEX_DXT1) {
        unsigned block_bytes=t->format==KZ_TEX_DXT1?8:16;
        for(unsigned y=t->first_row&~3u;y<end;y+=4) {
            uint64_t at=(uint64_t)(y/4)*block_cols(t)*block_bytes;
            for(unsigned x=0;x<t->w;x+=4,at+=block_bytes) {
                /* Read each block into local scratch before inspecting fields. */
                _Alignas(16) uint8_t local[16];
                copy_part(local,s,cap,at,block_bytes);
                dxt_block(t,local,x,y,max32(y,t->first_row),min32(y+4,end),d,dst_pitch);
            }
        }
    } else {
        unsigned b=bits(t->format), n=ceildiv(t->w*b,8), step=src_row(t);
        if (!t->swizzled) {
            for (unsigned y=t->first_row;y<end;y++) piece(t,d+(size_t)y*dst_pitch,s,cap,(uint64_t)y*step,n,t->w);
        } else if (!(t->w*b&127u) && !(step&15u) && step>=n && ext<=cap &&
                   !(t->first_row&7u) && !(end&7u) && !((uintptr_t)s&15u)) {
            /* Whole bands of complete, disjoint source tiles. Bounds and
             * alignment were proved once, so no per-segment fallback checks. */
            unsigned expand=t->format==KZ_TEX_CLUT4&&t->expand_clut4;
            unsigned ix=t->format==KZ_TEX_CLUT16||t->format==KZ_TEX_CLUT32;
            unsigned width=expand?32:ix?(t->format==KZ_TEX_CLUT16?8:4):16;
            for(unsigned y=t->first_row;y<end;y+=8) {
                const uint8_t *tile=s+(size_t)y*step;
                uint8_t *out=d+(size_t)y*dst_pitch;
                for(unsigned x=0;x<n;x+=16,tile+=128,out+=width) {
                    if(expand)tile_p4(out,tile,dst_pitch);
                    else if(ix)tile_index(out,tile,dst_pitch,t->shift,t->mask,t->format);
                    else tile_copy(out,tile,dst_pitch);
                }
            }
        } else {
            /* Walk 128-byte physical blocks in source order. A sliced band
             * visits only the selected 16-byte segments inside each block. */
            for (unsigned y=t->first_row&~7u;y<end;y+=8) {
                uint64_t band=(uint64_t)(y/8)*(step/16)*128;
                for (unsigned x=0;x<n;x+=16) {
                    unsigned pixels=min32(t->w-x*8/b,128/b), bytes=min32(16,n-x);
                    unsigned out=t->format==KZ_TEX_CLUT4&&t->expand_clut4?x*2:
                        t->format==KZ_TEX_CLUT16?x/2:t->format==KZ_TEX_CLUT32?x/4:x;
                    uint64_t at=band+(uint64_t)(x/16)*128;
                    for(unsigned j=max32(y,t->first_row);j<min32(y+8,end);j++)
                        piece(t,d+(size_t)j*dst_pitch+out,s,cap,at+16*(j-y),bytes,pixels);
                }
            }
        }
    }
    return (int)total;
}

static uint32_t e5(uint32_t x){return (x<<3)|(x>>2);}
static uint32_t e6(uint32_t x){return (x<<2)|(x>>4);}
static uint32_t color(uint32_t f,uint32_t v){
    switch(f){
    case 0:return rgb(e5(v&31),e6((v>>5)&63),e5(v>>11))|0xff000000u;
    case 1:return rgb(e5(v&31),e5((v>>5)&31),e5((v>>10)&31))|(v>>15)*0xff000000u;
    case 2:return ((v&15)|((v&0xf0)<<4)|((v&0xf00)<<8)|((v&0xf000)<<12))*17u;
    default:return v;
    }
}
int kz_tex_palette_checked(uint32_t f,uint32_t shift,uint32_t mask,uint32_t start,
                           const void *clut,uint32_t clut_bytes,uint32_t entries,
                           void *rgba,uint32_t rgba_bytes){
    if(f>3||shift>31||mask>255||start>511||(entries!=16&&entries!=256))return KZ_TEX_ARGUMENT;
    unsigned total=entries*4;
    if(!rgba)return (int)total;
    if(rgba_bytes<total)return KZ_TEX_SIZE;
    if(!clut&&clut_bytes)return KZ_TEX_ARGUMENT;
    if(overlap(clut,clut_bytes,rgba,total))return KZ_TEX_OVERLAP;
    unsigned width=f==3?4:2,u=min32(512,clut_bytes/width);
    const uint8_t *s=clut;uint8_t *d=rgba;
    if(f==3&&shift==0&&(mask&(entries-1))==entries-1&&!(start&(entries-1))) {
        copy_part(d,s,u*4,(uint64_t)start*4,total);
        return (int)total;
    }
    /* A monotonically read contiguous prefix, independent of lookup order.
     * At most 512 entries; only source entries through the largest used index. */
    uint32_t work[512];
    unsigned lim=min32(u,1+(start|((entries-1)>>shift&mask)));
    for(unsigned j=0;j<lim;j++) work[j]=color(f,width==2?load16(s+j*2):load32(s+j*4));
    for(unsigned j=0;j<entries;j++) {
        unsigned i=((j>>shift)&mask)|start;
        put32(d+4*j,i<lim?work[i]:0);
    }
    return (int)total;
}
int kz_tex_palette(uint32_t f,uint32_t shift,uint32_t mask,uint32_t start,const void *clut,
                   uint32_t clut_bytes,uint32_t entries,uint32_t *rgba){
    return kz_tex_palette_checked(f,shift,mask,start,clut,clut_bytes,entries,rgba,
                                  entries<=256?entries*4:0);
}

/* XXH64, seed 0, implemented from xxHash's public algorithm specification.
 * https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md */
#define P1 UINT64_C(11400714785074694791)
#define P2 UINT64_C(14029467366897019727)
#define P3 UINT64_C(1609587929392839161)
#define P4 UINT64_C(9650029242287828579)
#define P5 UINT64_C(2870177450012600261)
static uint64_t rol(uint64_t v,unsigned n){return (v<<n)|(v>>(64-n));}
static uint64_t hx(uint64_t h,uint64_t v){return rol(h+v*P2,31)*P1;}
uint64_t kz_tex_hash64(const void *src,uint32_t src_bytes){
    const uint8_t *s=src;uint32_t n=src_bytes;uint64_t h=P5;
    if(n>=32){
        uint64_t a=P1+P2,b=P2,c=0,d=0-P1;
        do{
            a=hx(a,load64(s));b=hx(b,load64(s+8));c=hx(c,load64(s+16));d=hx(d,load64(s+24));
            s+=32;n-=32;
        }while(n>=32);
        h=rol(a,1)+rol(b,7)+rol(c,12)+rol(d,18);
        h=(h^hx(0,a))*P1+P4;h=(h^hx(0,b))*P1+P4;
        h=(h^hx(0,c))*P1+P4;h=(h^hx(0,d))*P1+P4;
    }
    h+=src_bytes;
    while(n>=8){h=rol(h^hx(0,load64(s)),27)*P1+P4;s+=8;n-=8;}
    if(n>=4){h=rol(h^(load32(s)*P1),23)*P2+P3;s+=4;n-=4;}
    while(n--){h=rol(h^(*s++*P5),11)*P1;}
    h^=h>>33;h*=P2;h^=h>>29;h*=P3;return h^(h>>32);
}
