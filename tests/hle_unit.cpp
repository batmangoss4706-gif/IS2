// Native library routines must match the interpreted originals exactly.
#include "ps2core/ee.h"
#include "ps2core/bus.h"
#include <cstdio>
#include <cstring>
#include <random>
using namespace ps2;
static const uint32_t code[] = {0x2408005Au,0x90870000u,0x28E20041u,0x14400004u,0x24840001u,0x24E30020u,0x0107102Au,
 0x0062380Au,0x90A60000u,0x28C20041u,0x14400004u,0x24A50001u,0x24C30020u,0x0106102Au,0x0062300Au,0x10E00003u,
 0x00000000u,0x50E6FFF0u,0x90870000u,0x03E00008u,0x00E61023u};
static const uint32_t code2[] = {0x10000003u,0x90A30000u,0x24A50001u,0x90A30000u,0x90820000u,0x00433023u,0x14C00003u,
 0x00000000u,0x5460FFF9u,0x24840001u,0x04C10003u,0x24030001u,0x10000003u,0x2406FFFFu,0x28C20001u,0x0062300Au,0x03E00008u,0x00C0102Du};
struct R { uint64_t r[9]; uint64_t n; };
static R call(EE& ee, Bus& bus, uint32_t fn) {
  ee.gpr[4].lo=0x300000; ee.gpr[5].lo=0x300100; ee.gpr[3].lo=0x1234; ee.gpr[31].lo=0x10000;
  ee.pc=fn; ee.nextPc=fn+4; uint64_t c0=ee.instructionCount;
  while (ee.pc != 0x10000) ee.run(1);
  R r; for(int i=0;i<9;i++) r.r[i]=ee.gpr[i].lo; r.n=ee.instructionCount-c0; return r;
}
int main(){
  Bus bus; EE ee(bus);
  for (int i=0;i<21;i++){ bus.write32(0x100000+i*4,code[i]); bus.write32(0x200000+i*4,code[i]); }
  for (int i=0;i<18;i++){ bus.write32(0x100400+i*4,code2[i]); bus.write32(0x200400+i*4,code2[i]); }
  if (ee.installLibHooks(0x200000,0x200500)!=2){puts("no hook");return 1;}
  bus.write32(0x10000,0x1000FFFF); bus.write32(0x10004,0);
  std::mt19937 g(1); const char al[]="aAbBzZ09_@[`{\x80\xff";
  for (int t=0;t<200000;t++){
    int l1=g()%6,l2=g()%6; char s1[8]={0},s2[8]={0};
    for(int i=0;i<l1;i++) s1[i]=al[g()%15]; for(int i=0;i<l2;i++) s2[i]=al[g()%15];
    if (g()%3==0) memcpy(s2,s1,8);
    for(int i=0;i<8;i++){bus.write8(0x300000+i,s1[i]);bus.write8(0x300100+i,s2[i]);}
    R a=call(ee,bus,0x100000), b=call(ee,bus,0x200000);
    R a2=call(ee,bus,0x100400), b2=call(ee,bus,0x200400);
    if (memcmp(&a2,&b2,sizeof a2)){ printf("strcmp mismatch t=%d n %llu %llu\n",t,(unsigned long long)a2.n,(unsigned long long)b2.n); for(int i=0;i<9;i++) printf(" r%d %llx %llx\n",i,(unsigned long long)a2.r[i],(unsigned long long)b2.r[i]); return 1;}
    if (memcmp(&a,&b,sizeof a)){ printf("mismatch t=%d n %llu %llu\n",t,(unsigned long long)a.n,(unsigned long long)b.n); for(int i=0;i<9;i++) printf(" r%d %llx %llx\n",i,(unsigned long long)a.r[i],(unsigned long long)b.r[i]); return 1;}
  }
  // MC3 list lookup (calls stricmp at 0x4328A0): interpreted vs native, on two buses.
  {
    static const uint32_t find[] = {
      0x27BDFFE0u,0xFFB10008u,0xFFBF0010u,0xFFB00000u,0x8C900000u,0x1200000Cu,0x00A0882Du,0x8E040000u,
      0x1091000Au,0x26020004u,0x0C10CA28u,0x0220282Du,0x54400003u,0x8E10000Cu,0x10000004u,0x26020004u,
      0x5600FFF7u,0x8E040000u,0x0000102Du,0xDFB00000u,0xDFB10008u,0xDFBF0010u,0x03E00008u,0x27BD0020u};
    Bus b1, b2; EE e1(b1), e2(b2);
    for (Bus* b : {&b1, &b2}) {
      for (int i = 0; i < 24; i++) b->write32(0x20BF10 + i * 4, find[i]);
      for (int i = 0; i < 21; i++) b->write32(0x4328A0 + i * 4, code[i]);
      b->write32(0x10000, 0x1000FFFF); b->write32(0x10004, 0);
    }
    if (e2.installLibHooks(0x200000, 0x440000) != 2) { puts("find hook not installed"); return 1; }
    const char* names[] = {"car", "CAR", "wheel", "Wheel_L", "body", "", "x", "BODY2", "rim", "Rim"};
    for (int t = 0; t < 20000; t++) {
      // list header at 0x500000 -> nodes at 0x500100 + 16*k: {name ptr, data, data, next}
      int len = g() % 6;
      for (Bus* b : {&b1, &b2}) {
        b->write32(0x500000, len ? 0x500100 : 0);
        for (int k = 0; k < len; k++) {
          const uint32_t node = 0x500100 + 16 * k, nm = 0x501000 + 64 * k;
          b->write32(node, nm); b->write32(node + 12, k + 1 < len ? node + 16 : 0);
          const char* src = names[(t * 7 + k * 3) % 10];
          for (int i = 0; i < 16; i++) b->write8(nm + i, i < (int)strlen(src) ? src[i] : 0);
        }
        const char* key = names[(t * 5) % 10];
        for (int i = 0; i < 16; i++) b->write8(0x502000 + i, i < (int)strlen(key) ? key[i] : 0);
      }
      const uint64_t keyPtr = (t % 9 == 0 && len) ? 0x501000 : 0x502000;   // sometimes the same pointer
      R res[2];
      EE* es[2] = {&e1, &e2};
      for (int k = 0; k < 2; k++) {
        EE& e = *es[k];
        e.gpr[4].lo = 0x500000; e.gpr[5].lo = keyPtr; e.gpr[16].lo = 0x1111; e.gpr[17].lo = 0x2222;
        e.gpr[29].lo = 0x700000; e.gpr[31].lo = 0x10000; e.pc = 0x20BF10; e.nextPc = 0x20BF14;
        const uint64_t c0 = e.instructionCount;
        while (e.pc != 0x10000) e.run(1);
        for (int i = 0; i < 9; i++) res[k].r[i] = e.gpr[i].lo;
        res[k].n = e.instructionCount - c0;
        if (e.gpr[29].lo != 0x700000 || e.gpr[16].lo != 0x1111 || e.gpr[17].lo != 0x2222) { printf("find: frame not restored (%d)\n", k); return 1; }
      }
      if (memcmp(&res[0], &res[1], sizeof res[0]) || b1.read64(0x700000 - 32) != b2.read64(0x700000 - 32) ||
          b1.read64(0x700000 - 16) != b2.read64(0x700000 - 16)) {
        printf("find mismatch t=%d len=%d n %llu %llu\n", t, len, (unsigned long long)res[0].n, (unsigned long long)res[1].n);
        for (int i = 0; i < 9; i++) printf(" r%d %llx %llx\n", i, (unsigned long long)res[0].r[i], (unsigned long long)res[1].r[i]);
        return 1;
      }
    }
  }
  puts("stricmp, strcmp and MC3 lookup hooks match");
}
