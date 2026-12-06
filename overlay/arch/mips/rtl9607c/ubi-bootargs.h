/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RTL9607C_UBI_BOOTARGS_H
#define RTL9607C_UBI_BOOTARGS_H
/* Compatibility with installed bootloaders using legacy short-form ubi.mtd.
 * The current UBI parser defaults the per-device enable_fm field to zero.
 * Preserve explicit per-device options and the last global conversion setting.
 * Caller supplies a separate buffer; no partial result is used on overflow.
 */
static int rtl_ubi_space(char c)
{
 return c==' ' || c=='\t' || c=='\r' || c=='\n';
}
static int rtl_ubi_bootargs(const char *input,char *out,size_t capacity)
{
 static const char suffix[]=",0,0,-1,1";
 const char *p=input;int enabled=0,changed=0;size_t used=0;
 while(*p) {
  while(rtl_ubi_space(*p))p++;
  const char *end=p;while(*end&&!rtl_ubi_space(*end))end++;
  size_t n=(size_t)(end-p);
  if(n>=19&&!memcmp(p,"ubi.fm_autoconvert=",19)) {
   const char *v=p+19;size_t m=n-19;
   enabled=(m==1&&(*v=='1'||*v=='y'||*v=='Y')) || (m==4&&!memcmp(v,"true",4)) || (m==2&&!memcmp(v,"on",2));
  }
  p=end;
 }
 p=input;
 while(*p) {
  if(rtl_ubi_space(*p)) {
   if(used+1>=capacity)return -1;
   out[used++]=*p++;continue;
  }
  const char *end=p;while(*end&&!rtl_ubi_space(*end))end++;
  size_t n=(size_t)(end-p);
  int fix=enabled&&n>8&&!memcmp(p,"ubi.mtd=",8)&&!memchr(p+8,',',n-8) && n-8+sizeof(suffix)-1<64;
  size_t extra=fix?sizeof(suffix)-1:0;
  if(n>=capacity || used>=capacity-n || extra>=capacity-used-n)return -1;
  memcpy(out+used,p,n);used+=n;
  if(fix){memcpy(out+used,suffix,extra);used+=extra;changed++;}
  p=end;
 }
 if(used>=capacity)return -1;
 out[used]=0;return changed;
}
#endif
