#include "nnnix.h"
#include "nnfont.h"
int main(void) {
 struct nnfont a,b;
 if (nnfont_open(&a,"/usb/WQY12.NNF")) return 1;
 if (nnfont_open(&b,"/usb/WQY12.NNF")) { nnfont_close(&a); return 2; }
 uint8_t x[18],y[18]; unsigned pixels=0; int good=1;
 const uint32_t codes[]={0x4e2d,0x6587,0x6e2c,0x8a66,0x9ad4};
 for(unsigned i=0;i<5;++i) {
  int ax=nnfont_glyph(&a,codes[i],x,sizeof x), by=nnfont_glyph(&b,codes[i],y,sizeof y);
  if (ax!=12 || by!=12 || memcmp(x,y,18)) { good=0; break; }
  for(unsigned r=0;r<12;++r) for(unsigned c=0;c<12;++c) pixels+=nnfont_pixel(&a,x,c,r);
 }
 nnfont_close(&a); nnfont_close(&b);
 printf("reuse: %s, two handles, glyph bytes 18, ink %u\n",good?"OK":"FAIL",pixels);
 return good?0:3;
}
