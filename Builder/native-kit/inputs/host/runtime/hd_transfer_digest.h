#ifndef HD_TRANSFER_DIGEST_H
#define HD_TRANSFER_DIGEST_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct { uint32_t h[8]; uint64_t bytes; uint8_t b[64]; size_t used; } HdSha256;
static uint32_t hd_rotr(uint32_t x, unsigned n){return (x>>n)|(x<<(32-n));}
static void hd_sha_block(HdSha256 *s,const uint8_t *p){
 static const uint32_t k[64]={0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
 uint32_t w[64]; for(unsigned i=0;i<16;i++) w[i]=(uint32_t)p[4*i]<<24|(uint32_t)p[4*i+1]<<16|(uint32_t)p[4*i+2]<<8|p[4*i+3];
 for(unsigned i=16;i<64;i++){uint32_t a=w[i-15],b=w[i-2]; w[i]=(hd_rotr(a,7)^hd_rotr(a,18)^(a>>3))+w[i-16]+(hd_rotr(b,17)^hd_rotr(b,19)^(b>>10))+w[i-7];}
 uint32_t a=s->h[0],b=s->h[1],c=s->h[2],d=s->h[3],e=s->h[4],f=s->h[5],g=s->h[6],h=s->h[7];
 for(unsigned i=0;i<64;i++){uint32_t t1=h+(hd_rotr(e,6)^hd_rotr(e,11)^hd_rotr(e,25))+((e&f)^(~e&g))+k[i]+w[i]; uint32_t t2=(hd_rotr(a,2)^hd_rotr(a,13)^hd_rotr(a,22))+((a&b)^(a&c)^(b&c)); h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;}
 s->h[0]+=a;s->h[1]+=b;s->h[2]+=c;s->h[3]+=d;s->h[4]+=e;s->h[5]+=f;s->h[6]+=g;s->h[7]+=h;
}
static void hd_sha_init(HdSha256 *s){static const uint32_t iv[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};memcpy(s->h,iv,sizeof iv);s->bytes=0;s->used=0;}
static void hd_sha_update(HdSha256 *s,const void *data,size_t n){const uint8_t *p=data;s->bytes+=n;while(n){size_t z=64-s->used;if(z>n)z=n;memcpy(s->b+s->used,p,z);s->used+=z;p+=z;n-=z;if(s->used==64){hd_sha_block(s,s->b);s->used=0;}}}
static void hd_sha_finish(HdSha256 *s,uint8_t out[32]){uint64_t bits=s->bytes*8; uint8_t pad[128]={0x80}; size_t n=s->used<56?56-s->used:120-s->used;hd_sha_update(s,pad,n);for(unsigned i=0;i<8;i++)pad[i]=(uint8_t)(bits>>(56-8*i));hd_sha_update(s,pad,8);for(unsigned i=0;i<8;i++)for(unsigned j=0;j<4;j++)out[4*i+j]=(uint8_t)(s->h[i]>>(24-8*j));}
/* Digest same equivalence class as HD01: complete indices plus used palette entries. */
static void hd_transfer_digest(const uint32_t h[8],const uint8_t *p,size_t n,uint8_t out[32]){
 HdSha256 s;hd_sha_init(&s);static const char domain[]="Nitro-HD-transfer-v1";hd_sha_update(&s,domain,sizeof domain);
 for(unsigned i=0;i<6;i++){uint8_t v[4]={(uint8_t)h[i],(uint8_t)(h[i]>>8),(uint8_t)(h[i]>>16),(uint8_t)(h[i]>>24)};hd_sha_update(&s,v,4);}
 unsigned entries=0,palette=0;if(h[4] && (h[3]==0x8b92||h[3]==0x8b94) && n==32u+((uint64_t)h[1]*h[2]+1u)/2u){entries=16;palette=32;}else if(h[4] && (h[3]==0x8b97||h[3]==0x8b99) && n==512u+(uint64_t)h[1]*h[2]){entries=256;palette=512;}
 if(entries){bool used[256]={false};for(size_t i=palette;i<n;i++){if(entries==16){used[p[i]>>4]=true;used[p[i]&15]=true;}else used[p[i]]=true;}hd_sha_update(&s,p+palette,n-palette);for(unsigned i=0;i<entries;i++)if(used[i])hd_sha_update(&s,p+2*i,2);}
 else { hd_sha_update(&s,p,n); }
 hd_sha_finish(&s,out);
}
#endif
