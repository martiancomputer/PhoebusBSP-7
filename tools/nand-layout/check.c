/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Offline verifier only: this utility never opens an MTD device for writing. */
#define _GNU_SOURCE
#include "trust.h"
#include "metadata.h"
#include "firmware.h"
#include <archive.h>
#include <archive_entry.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <mtd/mtd-user.h>
#include <unistd.h>
#define MAX_ENTRIES 8192
struct item { char path[256]; int link; };
static int regular_read(const char *path,char *data,size_t capacity) {
 int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);struct stat st;
 if(fd<0)return -1;
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<=0||(uint64_t)st.st_size>=capacity){close(fd);return -1;}
 size_t used=0;
 while(used<(size_t)st.st_size){ssize_t n=read(fd,data+used,(size_t)st.st_size-used);if(n<=0){close(fd);return -1;}used+=(size_t)n;}
 close(fd);data[used]=0;return (int)used;
}
static int hex64(const char *s){return strlen(s)==64&&strspn(s,"0123456789abcdef")==64;}
static int safe_path(const char *path) {
 if(!*path||*path=='/'||strlen(path)>=256)return 0;
 const char *p=path;
 while(*p){const char *end=strchr(p,'/');size_t n=end?(size_t)(end-p):strlen(p);
  if(!n||(n==1&&*p=='.')||(n==2&&!memcmp(p,"..",2)))return 0;
  if(!end) break;
  p=end+1;
  if(!*p) break;
 }
 size_t root=strcspn(path,"/");
 const char *const allowed[]={"config","credentials","tailscale","rpk","xpkg"};
 for(unsigned i=0;i<5;i++)if(strlen(allowed[i])==root&&!memcmp(path,allowed[i],root))return 1;
 return 0;
}
static int safe_link(const char *path,const char *target) {
 if(strncmp(path,"rpk/",4)&&strncmp(path,"xpkg/",5))return 0;
 if(!target||!strlen(target)||strlen(target)>=256)return 0;
 if(*target=='/') {
  const char *prefix="/run/rpk/store/";size_t n=strlen(prefix);
  return !strncmp(path,"xpkg/",5)&&!strncmp(target,prefix,n)&&strlen(target)>n+64&&
    strspn(target+n,"0123456789abcdef")==64&&target[n+64]=='/'&&!strstr(target,"/../");
 }
 unsigned depth=0;for(const char *p=path;*p;p++)if(*p=='/')depth++;
 char copy[256];strcpy(copy,target);char *save;
 for(char *p=strtok_r(copy,"/",&save);p;p=strtok_r(NULL,"/",&save)) {
  if(!strcmp(p,"..")){if(depth<=1)return 0;depth--;}
  else if(strcmp(p,"."))depth++;
 }
 return 1;
}
static int config_check(const char *path) {
 struct item *items=calloc(MAX_ENTRIES,sizeof(*items));if(!items)return -1;
 struct archive *a=archive_read_new();if(!a){free(items);return -1;}
 archive_read_support_format_tar(a);archive_read_support_filter_none(a);
 int result=-1;unsigned count=0;uint64_t total=0;
 if(archive_read_open_filename(a,path,32768)!=ARCHIVE_OK)goto done;
 struct archive_entry *entry;int status;
 while((status=archive_read_next_header(a,&entry))==ARCHIVE_OK) {
  const char *name=archive_entry_pathname(entry);if(!name||!safe_path(name)||count==MAX_ENTRIES)goto done;
  char canonical[256];strcpy(canonical,name);size_t n=strlen(canonical);if(n&&canonical[n-1]=='/')canonical[n-1]=0;
  for(unsigned i=0;i<count;i++)if(!strcmp(items[i].path,canonical))goto done;
  if(archive_entry_hardlink(entry)||(archive_entry_perm(entry)&07000)||
     archive_entry_uid(entry)<0||archive_entry_uid(entry)>65534||
     archive_entry_gid(entry)<0||archive_entry_gid(entry)>65534)goto done;
  int type=archive_entry_filetype(entry);
  if(type==AE_IFLNK&&!safe_link(canonical,archive_entry_symlink(entry)))goto done;
  if(type!=AE_IFREG&&type!=AE_IFDIR&&type!=AE_IFLNK)goto done;
  if(archive_entry_size(entry)<0)goto done;
  total+=(uint64_t)archive_entry_size(entry);if(total>64u*1024u*1024u)goto done;
  strcpy(items[count].path,canonical);items[count++].link=type==AE_IFLNK;
  if(archive_read_data_skip(a)!=ARCHIVE_OK)goto done;
 }
 if(status!=ARCHIVE_EOF||!count)goto done;
 for(unsigned i=0;i<count;i++)for(unsigned j=0;j<count;j++) {
  size_t n=strlen(items[j].path);
  if(items[j].link&&!strncmp(items[i].path,items[j].path,n)&&items[i].path[n]=='/')goto done;
 }
 result=0;
done:archive_read_free(a);free(items);return result;
}
static int geometry_check(const char *path) {
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);struct mtd_info_user info;
 if(fd<0)return -1;
 if(ioctl(fd,MEMGETINFO,&info)||info.type!=MTD_NANDFLASH||info.size!=0x7e00000||
    info.erasesize!=131072||info.writesize!=2048||info.oobsize!=64){close(fd);return -1;}
 unsigned bad=0;
 for(int64_t offset=0;offset<0x7e00000;offset+=131072){
  int status=ioctl(fd,MEMGETBADBLOCK,&offset);
  if(status<0){close(fd);return -1;}if(status)bad++;
 }
 close(fd);
 if(bad>8){fputs("insufficient conservative reserve for this fixed layout\n",stderr);return -1;}
 printf("PASS: NAND geometry and reserve admission (%u bad blocks)\n",bad);return 0;
}
int main(int argc,char **argv) {
 if(argc==3&&!strcmp(argv[1],"--geometry"))return geometry_check(argv[2])?1:0;
 if(argc==3&&!strcmp(argv[1],"--config-only"))return config_check(argv[2])?1:0;
 if(argc!=4){fputs("usage: system-layout-check BUNDLE EXPECTED_DEVICE ROOT_PUBLIC_KEY\n",stderr);return 2;}
 char path[1024],root[128],body[4096],auth[1024],sig[1024],error[256]="";
 if(regular_read(argv[3],root,sizeof(root))!=65||root[64]!='\n'||!hex64(argv[2]))goto bad;
 root[64]=0;
 snprintf(auth,sizeof(auth),"%s/authorization",argv[1]);snprintf(sig,sizeof(sig),"%s/authorization.sig",argv[1]);
 struct rpk_trust trust;
 if(rpk_trust_load(root,auth,sig,0,0,&trust,error,sizeof(error)))goto bad;
 snprintf(path,sizeof(path),"%s/layout",argv[1]);snprintf(sig,sizeof(sig),"%s/layout.sig",argv[1]);
 if(rpk_verify_layout_manifest(&trust,path,sig,error,sizeof(error)))goto bad;
 int length=regular_read(path,body,sizeof(body));if(length<0)goto bad;
 char board[32],device[65],hashes[3][65],extra;unsigned long long offset,size,bytes[3];
 if(sscanf(body,"XPKG-SYSTEM-LAYOUT-1\nboard %31s\ndevice %64s\noffset %llu\nsize %llu\nkernel %64s %llu\nubi %64s %llu\nconfig %64s %llu\n%c",board,device,&offset,&size,hashes[0],&bytes[0],hashes[1],&bytes[1],hashes[2],&bytes[2],&extra)!=10)goto bad;
 char canonical[4096];int n=snprintf(canonical,sizeof(canonical),"XPKG-SYSTEM-LAYOUT-1\nboard %s\ndevice %s\noffset %llu\nsize %llu\nkernel %s %llu\nubi %s %llu\nconfig %s %llu\n",board,device,offset,size,hashes[0],bytes[0],hashes[1],bytes[1],hashes[2],bytes[2]);
 if(n!=length||memcmp(canonical,body,(size_t)length)||strcmp(board,"rtl9607cv2")||strcmp(device,argv[2])||offset!=0x200000||size!=0x7e00000)goto bad;
 if(bytes[0]>48u*1024u*1024u)goto bad;
 const char *const files[]={"kernel.img","system.ubi","config.tar"};
 for(unsigned i=0;i<3;i++) {
  uint64_t actual;char digest[65];
  if(!hex64(hashes[i])||!bytes[i]||bytes[i]>(i==2?8u:64u)*1024u*1024u)goto bad;
  snprintf(path,sizeof(path),"%s/%s",argv[1],files[i]);
  if(rpk_sha256_file_limit(path,64u*1024u*1024u,digest,&actual,error,sizeof(error))||actual!=bytes[i]||strcmp(digest,hashes[i]))goto bad;
  if(i==0&&rpk_firmware_image_check(path,actual,error,sizeof(error)))goto bad;
  if(i==1&&actual%131072)goto bad;
  if(i==2&&config_check(path))goto bad;
 }
 puts("PASS: signed layout, device identity, all payload hashes, kernel CRC and configuration archive; no device writes");return 0;
bad:fprintf(stderr,"system-layout-check: rejected: %s\n",*error?error:"layout, identity, hash or archive invalid");return 1;
}
