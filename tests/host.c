#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rdbcore.h"
static int rd(void *c, rdb_u32 b, rdb_u32 n, void *buf){FILE*f=c;fseek(f,(long)b*n,SEEK_SET);return fread(buf,1,n,f)!=n;}
static int wr(void *c, rdb_u32 b, rdb_u32 n, void *buf){FILE*f=c;fseek(f,(long)b*n,SEEK_SET);int r=fwrite(buf,1,n,f)!=n;fflush(f);return r;}
int main(int argc,char**argv){
  static unsigned char buf[2*RDB_MAX_BLOCKBYTES]; struct rdb_part p[RDB_MAX_PARTS]; int n,i,e;
  FILE*f=fopen(argv[1],"r+b"); struct rdb_dev d={0}; d.ctx=f;d.read=rd;d.write=wr;d.buf=buf;d.sectorbytes=atoi(argv[2]);
  if((e=rdb_find(&d))){printf("find: %s\n",rdb_errstr(e));return 1;}
  printf("RDB at %lu, blockbytes %lu\n",(unsigned long)d.rdbblock,(unsigned long)d.blockbytes);
  if((e=rdb_scan(&d,p,RDB_MAX_PARTS,&n))){printf("scan: %s\n",rdb_errstr(e));return 1;}
  for(i=0;i<n;i++)printf("  %-5s blk %lu flags %lu pri %ld cyl %lu-%lu rdbtype %08lx ondisk %s%08lx\n",p[i].name,(unsigned long)p[i].block,(unsigned long)p[i].flags,(long)p[i].bootpri,(unsigned long)p[i].lowcyl,(unsigned long)p[i].highcyl,(unsigned long)p[i].dostype,p[i].ondisk_ok?"":"(unread) ",(unsigned long)p[i].ondisk);
  for(i=3;i+1<argc;i+=2){ int k; for(k=0;k<n;k++) if(!strcmp(p[k].name,argv[i])) break;
     e=rdb_set_bootpri(&d,p[k].block,atol(argv[i+1])); printf("set %s=%s: %s\n",argv[i],argv[i+1],rdb_errstr(e)); }
  return 0;}
