#include "vc_mobile.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
// mkvol <path> <MiB> <FAT|exFAT> <cipher> <payload-file>
int main(int c, char **v){
  if (c<6) return 2;
  unlink(v[1]);
  VcCreateOptions o = {}; o.path=v[1]; o.password="desktop-compat-pw"; o.password_len=strlen(o.password);
  o.pim=1; o.size_bytes=strtoull(v[2],0,10)<<20; o.filesystem=v[3]; o.cipher=v[4]; o.kdf="HMAC-SHA-512"; o.full_format=1;
  int rc=vc_create_volume(&o); if(rc){fprintf(stderr,"create %d\n",rc);return 1;}
  VcOpenOptions op={}; op.path=v[1]; op.password=o.password; op.password_len=o.password_len; op.pim=1;
  int err=0; VcVolume *vol=vc_open(&op,&err); if(!vol){fprintf(stderr,"open %d\n",err);return 1;}
  rc=vc_import_file(vol,"/",v[5],"PAYLOAD.BIN"); vc_close(vol);
  if(rc){fprintf(stderr,"import %d\n",rc);return 1;}
  return 0;
}
