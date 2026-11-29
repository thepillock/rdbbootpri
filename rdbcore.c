/*
 * rdbcore.c - portable Rigid Disk Block (RDB) parsing / patching
 *
 * Layout references (devices/hardblocks.h, dos/filehandler.h), in longwords:
 *
 *   RigidDiskBlock         PartitionBlock
 *   0  rdb_ID 'RDSK'       0  pb_ID 'PART'
 *   1  rdb_SummedLongs     1  pb_SummedLongs
 *   2  rdb_ChkSum          2  pb_ChkSum
 *   3  rdb_HostID          3  pb_HostID
 *   4  rdb_BlockBytes      4  pb_Next
 *   5  rdb_Flags           5  pb_Flags
 *   6  rdb_BadBlockList    6-7 reserved
 *   7  rdb_PartitionList   8  pb_DevFlags
 *                          9-16  pb_DriveName (BCPL string, 32 bytes)
 *                          17-31 reserved
 *                          32-51 pb_Environment[20] (DosEnvec)
 *
 * Checksum rule: the signed sum of the first SummedLongs longwords is 0.
 */
#include <string.h>
#include "rdbcore.h"

#define PB_NEXT        4
#define PB_FLAGS       5
#define PB_NAME_BYTE   36
#define PB_ENV         32
#define DE_TABLESIZE   0
#define DE_SIZEBLOCK   1
#define DE_NUMHEADS    3
#define DE_BLKSPERTRACK 5
#define DE_LOWCYL      9
#define DE_UPPERCYL    10
#define DE_BOOTPRI     15
#define DE_DOSTYPE     16

rdb_u32 rdb_get32(const unsigned char *b, int i)
{
    b += i * 4;
    return ((rdb_u32)b[0] << 24) | ((rdb_u32)b[1] << 16) |
           ((rdb_u32)b[2] << 8)  |  (rdb_u32)b[3];
}

void rdb_put32(unsigned char *b, int i, rdb_u32 v)
{
    b += i * 4;
    b[0] = (unsigned char)(v >> 24);
    b[1] = (unsigned char)(v >> 16);
    b[2] = (unsigned char)(v >> 8);
    b[3] = (unsigned char)v;
}

static rdb_u32 sum_longs(const unsigned char *b, rdb_u32 n)
{
    rdb_u32 s = 0, i;
    for (i = 0; i < n; i++)
        s += rdb_get32(b, (int)i);
    return s & 0xFFFFFFFFUL;
}

int rdb_checksum_ok(const unsigned char *b, rdb_u32 blockbytes)
{
    rdb_u32 n = rdb_get32(b, 1);
    if (n < 3 || n > blockbytes / 4)
        return 0;
    return sum_longs(b, n) == 0;
}

void rdb_fix_checksum(unsigned char *b)
{
    rdb_u32 n = rdb_get32(b, 1);
    rdb_put32(b, 2, 0);
    rdb_put32(b, 2, (rdb_u32)(0 - sum_longs(b, n)) & 0xFFFFFFFFUL);
}

int rdb_find(struct rdb_dev *d)
{
    rdb_u32 blk;

    if (d->sectorbytes < 256 || d->sectorbytes > RDB_MAX_BLOCKBYTES)
        d->sectorbytes = 512;

    for (blk = 0; blk < RDB_LOCATION_LIMIT; blk++) {
        if (d->read(d->ctx, blk, d->sectorbytes, d->buf))
            return RDBE_IO;
        if (rdb_get32(d->buf, 0) != RDB_ID_RDSK)
            continue;
        if (!rdb_checksum_ok(d->buf, d->sectorbytes))
            return RDBE_BADSUM;

        d->rdbblock   = blk;
        d->blockbytes = rdb_get32(d->buf, 4);
        d->partlist   = rdb_get32(d->buf, 7);
        if (d->blockbytes < 256 || d->blockbytes > RDB_MAX_BLOCKBYTES ||
            (d->blockbytes & 3))
            return RDBE_BADPART;
        return RDBE_OK;
    }
    return RDBE_NORDB;
}

/* Read a PART block into d->buf and validate it. */
static int read_part(struct rdb_dev *d, rdb_u32 blk)
{
    if (blk < RDB_LOCATION_LIMIT && blk == d->rdbblock)
        return RDBE_BADPART;
    if (d->read(d->ctx, blk, d->blockbytes, d->buf))
        return RDBE_IO;
    if (rdb_get32(d->buf, 0) != RDB_ID_PART)
        return RDBE_BADPART;
    if (!rdb_checksum_ok(d->buf, d->blockbytes))
        return RDBE_BADSUM;
    return RDBE_OK;
}

/* Work out the partition's first sector from its DosEnvec (still in
 * d->buf) and read the dostype the filesystem actually wrote there. */
static void read_ondisk(struct rdb_dev *d, struct rdb_part *p)
{
    unsigned char *sec = d->buf + RDB_MAX_BLOCKBYTES;
    rdb_u32 fsbytes = rdb_get32(d->buf, PB_ENV + DE_SIZEBLOCK) * 4;
    rdb_u32 heads   = rdb_get32(d->buf, PB_ENV + DE_NUMHEADS);
    rdb_u32 bpt     = rdb_get32(d->buf, PB_ENV + DE_BLKSPERTRACK);
    rdb_u32 ss = d->sectorbytes, per, cylblocks, start;

    p->ondisk = 0;
    p->ondisk_ok = 0;
    if (p->tablesize < DE_BLKSPERTRACK || fsbytes < ss || heads == 0 || bpt == 0)
        return;
    per = fsbytes / ss;                           /* sectors per fs block */
    if (heads > 0xFFFFFFFFUL / bpt) return;
    cylblocks = heads * bpt;
    if (p->lowcyl && cylblocks > 0xFFFFFFFFUL / p->lowcyl) return;
    start = p->lowcyl * cylblocks;
    if (start && per > 0xFFFFFFFFUL / start) return;
    start *= per;                                 /* in device sectors    */
    if (d->read(d->ctx, start, ss, sec) == 0) {   /* beyond 4 GB -> error */
        p->ondisk = rdb_get32(sec, 0);
        p->ondisk_ok = 1;
    }
}

int rdb_scan(struct rdb_dev *d, struct rdb_part *parts, int max, int *count)
{
    rdb_u32 blk = d->partlist;
    int n = 0, guard = 0, err;

    *count = 0;
    while (blk != RDB_END) {
        if (++guard > RDB_MAX_PARTS)       /* loop in the chain */
            return RDBE_BADPART;
        if ((err = read_part(d, blk)) != RDBE_OK)
            return err;

        if (n < max) {
            struct rdb_part *p = &parts[n];
            unsigned len = d->buf[PB_NAME_BYTE];
            if (len > 30) len = 30;
            memcpy(p->name, d->buf + PB_NAME_BYTE + 1, len);
            p->name[len] = 0;
            p->block     = blk;
            p->flags     = rdb_get32(d->buf, PB_FLAGS);
            p->tablesize = rdb_get32(d->buf, PB_ENV + DE_TABLESIZE);
            p->lowcyl    = rdb_get32(d->buf, PB_ENV + DE_LOWCYL);
            p->highcyl   = rdb_get32(d->buf, PB_ENV + DE_UPPERCYL);
            p->bootpri   = p->tablesize >= DE_BOOTPRI
                         ? (rdb_s32)rdb_get32(d->buf, PB_ENV + DE_BOOTPRI) : 0;
            p->dostype   = p->tablesize >= DE_DOSTYPE
                         ? rdb_get32(d->buf, PB_ENV + DE_DOSTYPE) : 0;
            read_ondisk(d, p);    /* uses the second half of d->buf only */
            n++;
        }
        blk = rdb_get32(d->buf, PB_NEXT);
    }
    *count = n;
    return RDBE_OK;
}

int rdb_set_bootpri(struct rdb_dev *d, rdb_u32 partblock, rdb_s32 pri)
{
    unsigned char *verify = d->buf + RDB_MAX_BLOCKBYTES;
    int err;

    if (pri < -128 || pri > 127)
        return RDBE_RANGE;
    if ((err = read_part(d, partblock)) != RDBE_OK)
        return err;
    if (rdb_get32(d->buf, PB_ENV + DE_TABLESIZE) < DE_BOOTPRI)
        return RDBE_RANGE;

    rdb_put32(d->buf, PB_ENV + DE_BOOTPRI, (rdb_u32)pri);
    rdb_fix_checksum(d->buf);

    if (d->write(d->ctx, partblock, d->blockbytes, d->buf))
        return RDBE_IO;
    if (d->read(d->ctx, partblock, d->blockbytes, verify))
        return RDBE_IO;
    if (memcmp(d->buf, verify, d->blockbytes) != 0)
        return RDBE_VERIFY;
    return RDBE_OK;
}

const char *rdb_errstr(int err)
{
    switch (err) {
    case RDBE_OK:       return "OK";
    case RDBE_IO:       return "device I/O error";
    case RDBE_NORDB:    return "no RDB found in blocks 0-15";
    case RDBE_BADSUM:   return "RDB checksum error";
    case RDBE_BADPART:  return "corrupt partition list";
    case RDBE_NOTFOUND: return "partition not found in RDB";
    case RDBE_VERIFY:   return "verify after write failed";
    case RDBE_RANGE:    return "value out of range";
    default:            return "unknown error";
    }
}
