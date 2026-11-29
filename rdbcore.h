/*
 * rdbcore.h - portable Rigid Disk Block (RDB) parsing / patching
 *
 * Pure C, no Amiga headers. All on-disk values are read and written as
 * big-endian bytes, so this compiles and runs identically on the Amiga
 * and on a PC (used for host-side testing against disk images).
 */
#ifndef RDBCORE_H
#define RDBCORE_H

#if defined(AMIGA) || defined(__amigaos__) || defined(__AMIGA__) || defined(__VBCC__) || defined(__SASC)
typedef unsigned long rdb_u32;   /* 32-bit on every Amiga compiler */
typedef long          rdb_s32;
#else
#include <stdint.h>
typedef uint32_t rdb_u32;
typedef int32_t  rdb_s32;
#endif

#define RDB_ID_RDSK         0x5244534BUL   /* 'RDSK' */
#define RDB_ID_PART         0x50415254UL   /* 'PART' */
#define RDB_LOCATION_LIMIT  16             /* RDB must be in blocks 0..15 */
#define RDB_END             0xFFFFFFFFUL
#define RDB_MAX_PARTS       64
#define RDB_MAX_BLOCKBYTES  4096

/* PartitionBlock.pb_Flags */
#define RDB_PBF_BOOTABLE    0x1
#define RDB_PBF_NOMOUNT     0x2

/* Error codes */
#define RDBE_OK          0
#define RDBE_IO         -1   /* device read/write failed           */
#define RDBE_NORDB      -2   /* no RDSK block in blocks 0..15      */
#define RDBE_BADSUM     -3   /* checksum mismatch                  */
#define RDBE_BADPART    -4   /* broken partition list              */
#define RDBE_NOTFOUND   -5   /* partition not found                */
#define RDBE_VERIFY     -6   /* read-back after write didn't match */
#define RDBE_RANGE      -7   /* bad argument (priority/table size) */

/* Block I/O callback: transfer one block of 'bytes' bytes at block 'blk'.
 * Return 0 on success, nonzero on error. */
typedef int (*rdb_io_fn)(void *ctx, rdb_u32 blk, rdb_u32 bytes, void *buf);

struct rdb_dev {
    void      *ctx;
    rdb_io_fn  read;
    rdb_io_fn  write;
    rdb_u32    sectorbytes;   /* device sector size, used to find the RDB */
    rdb_u32    blockbytes;    /* filled by rdb_find (rdb_BlockBytes)      */
    rdb_u32    rdbblock;      /* filled by rdb_find                       */
    rdb_u32    partlist;      /* filled by rdb_find                       */
    unsigned char *buf;       /* caller-supplied buffer, >= 2*RDB_MAX_BLOCKBYTES
                                 (second half is used to verify writes)  */
};

struct rdb_part {
    rdb_u32 block;            /* block number of this PART block */
    char    name[32];         /* C string                        */
    rdb_u32 flags;            /* pb_Flags                        */
    rdb_s32 bootpri;          /* Environment[DE_BOOTPRI]         */
    rdb_u32 lowcyl;
    rdb_u32 highcyl;
    rdb_u32 dostype;
    rdb_u32 tablesize;        /* Environment[DE_TABLESIZE]       */
    rdb_u32 ondisk;           /* first longword of the partition (e.g.
                                 'DOS\3'), as actually formatted      */
    int     ondisk_ok;        /* 1 if ondisk could be read          */
};

int  rdb_find(struct rdb_dev *d);
int  rdb_scan(struct rdb_dev *d, struct rdb_part *parts, int max, int *count);
int  rdb_set_bootpri(struct rdb_dev *d, rdb_u32 partblock, rdb_s32 pri);
const char *rdb_errstr(int err);

/* exposed for testing */
rdb_u32 rdb_get32(const unsigned char *b, int longidx);
void    rdb_put32(unsigned char *b, int longidx, rdb_u32 v);
int     rdb_checksum_ok(const unsigned char *b, rdb_u32 blockbytes);
void    rdb_fix_checksum(unsigned char *b);

#endif
