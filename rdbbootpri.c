/*
 * RDBBootPri - set partition boot priorities in the Rigid Disk Block
 *
 * Usage:  RDBBootPri <drive>=<pri> [<drive>=<pri> ...] [LIST] [TEST] [REBOOT] [QUIET]
 *         RDBBootPri <drive> LIST
 *
 *   DH1=2 DH0=0   set boot priority of DH1 to 2 and DH0 to 0 (-128..127)
 *   WB1.3@34 WB3.0@39 WB3.1@40
 *                 pick by Kickstart: the partition with the highest exec
 *                 version not above the running ROM's gets 1, the others 0
 *                 (device names like DH0 or volume names like WB3.1 both work)
 *   LIST          show all partitions on the drive(s) named
 *   TEST          dry run: show what would change, write nothing
 *   REBOOT        reboot afterwards, but ONLY if something was changed
 *   QUIET         only print errors
 *
 * Return codes:
 *   0  (OK)     a priority was changed (or LIST only)
 *   5  (WARN)   everything was already set, nothing written
 *   10 (ERROR)  bad arguments / unknown drive / partition not in RDB
 *   20 (FAIL)   device error, bad RDB, or verify failure
 *
 * Runs on Kickstart 1.3 and later. The source only needs 1.3-era OS
 * definitions, so it compiles against either the 1.3 or the 3.x headers;
 * 2.0+ features are reached at runtime only when Exec is V36 or newer.
 *
 * Build for 1.3+ (amiga-gcc, which ships 1.3 headers for -mcrt=nix13):
 *   m68k-amigaos-gcc -O2 -o RDBBootPri rdbbootpri.c rdbcore.c -mcrt=nix13
 */
#include <exec/types.h>
#include <exec/nodes.h>
#include <exec/lists.h>
#include <exec/ports.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <devices/trackdisk.h>
#if defined(INCLUDE_VERSION) && INCLUDE_VERSION >= 36
#include <dos/dos.h>                 /* 2.0+ headers */
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#else
#include <libraries/dos.h>           /* 1.3 headers */
#include <libraries/dosextens.h>
#include <libraries/filehandler.h>
#endif
#include <proto/exec.h>
#include <proto/dos.h>

/* DosEnvec indices (dos/filehandler.h), defined here as 1.3 headers lack some */
#define ENV_TABLESIZE   0
#define ENV_LOWCYL      9
#define ENV_UPPERCYL    10
#define ENV_MEMBUFTYPE  12
#define ENV_MASK        14

/* TD_GETGEOMETRY / struct DriveGeometry arrived with 2.0 */
#define CMD_GETGEOMETRY 22
struct geometry {
    ULONG SectorSize, TotalSectors, Cylinders, CylSectors,
          Heads, TrackSectors, BufMemType;
    UBYTE DeviceType, Flags;
    UWORD Reserved;
};

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "rdbcore.h"

static const char version[] = "$VER: RDBBootPri 1.5 (29.11.2026)";

#define MAX_ITEMS 16

struct item {
    char name[32];       /* DOS device name without colon */
    LONG pri;
    int  set;            /* 1 = assignment, 0 = just named (for LIST) */
    int  kick;           /* NAME@VER: boot this from exec VER upwards */
};

struct dosinfo {
    char  devname[64];   /* exec device, e.g. "scsi.device" */
    ULONG unit;
    ULONG flags;
    ULONG lowcyl, highcyl;
    ULONG memtype;
    ULONG mask;
    int   byvolume;      /* found via its volume name */
};

struct amigadev {
    struct MsgPort  *port;
    struct IOStdReq *io;
    int              open;
};

static int quiet = 0;

#define INFO(x) do { if (!quiet) { printf x; } } while (0)

/* ------------------------------------------------------------------ */

static int stricmp_(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = toupper((unsigned char)*a++), cb = toupper((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return toupper((unsigned char)*a) - toupper((unsigned char)*b);
}

static UWORD exec_version(void)
{
    return (*(struct Library **)4L)->lib_Version;   /* AbsExecBase */
}

/* Case-insensitive compare of a BCPL string with a C string */
static int bstr_eq(BSTR b, const char *s)
{
    UBYTE *p = (UBYTE *)BADDR(b);
    ULONG len, i;

    if (!p) return 0;
    len = p[0];
    if (len && p[len] == 0) len--;           /* tolerate an included NUL */
    if (strlen(s) != len) return 0;
    for (i = 0; i < len; i++)
        if (toupper(p[i + 1]) != toupper((unsigned char)s[i]))
            return 0;
    return 1;
}

static int copy_devinfo(struct DeviceNode *dn, struct dosinfo *out);

/* Look up a DOS device and copy out what we need, walking
 * DosInfo->di_DevInfo under Forbid(). This works on every Kickstart and
 * avoids needing the 2.0 LockDosList()/FindDosEntry() declarations. The
 * walk is short and only reads; nothing is kept after Permit(). */
static int find_dosdev(const char *name, struct dosinfo *out)
{
    struct RootNode *rn;
    struct DosInfo *di;
    struct DeviceNode *dn;
    int ok = 0;

    void *voltask = NULL;

    memset(out, 0, sizeof(*out));
    Forbid();
    rn = (struct RootNode *)((struct DosLibrary *)DOSBase)->dl_Root;
    di = (struct DosInfo *)BADDR(rn->rn_Info);

    /* First try a device name (DH0). Volume nodes share the DeviceNode
       layout for dn_Type/dn_Task/dn_Name, so remember a matching volume
       (WB3.1) in the same pass. */
    for (dn = (struct DeviceNode *)BADDR(di->di_DevInfo); dn;
         dn = (struct DeviceNode *)BADDR(dn->dn_Next)) {
        if (!bstr_eq(dn->dn_Name, name))
            continue;
        if (dn->dn_Type == DLT_DEVICE) {
            ok = copy_devinfo(dn, out);
            break;
        }
        if (dn->dn_Type == DLT_VOLUME && dn->dn_Task && !voltask)
            voltask = dn->dn_Task;
    }

    /* Volume name: find the device whose handler serves that volume */
    if (!ok && voltask) {
        for (dn = (struct DeviceNode *)BADDR(di->di_DevInfo); dn;
             dn = (struct DeviceNode *)BADDR(dn->dn_Next)) {
            if (dn->dn_Type == DLT_DEVICE && (void *)dn->dn_Task == voltask) {
                ok = copy_devinfo(dn, out);
                out->byvolume = 1;
                break;
            }
        }
    }
    Permit();
    return ok;
}

static int copy_devinfo(struct DeviceNode *dn, struct dosinfo *out)
{
    int ok = 0;
    {
        ULONG startup = (ULONG)dn->dn_Startup;

        /* Handlers may keep small integers or nothing in dn_Startup */
        if (startup > 64) {
            struct FileSysStartupMsg *fssm = (struct FileSysStartupMsg *)BADDR(startup);
            if (((ULONG)fssm & 1) == 0 && fssm->fssm_Device && fssm->fssm_Environ) {
                UBYTE *bs = (UBYTE *)BADDR(fssm->fssm_Device);
                ULONG *env = (ULONG *)BADDR(fssm->fssm_Environ);
                ULONG len = bs[0];

                if (len > 0 && len < sizeof(out->devname) && env[ENV_TABLESIZE] >= ENV_UPPERCYL) {
                    memcpy(out->devname, bs + 1, len);
                    out->devname[len] = 0;
                    out->unit    = fssm->fssm_Unit;
                    out->flags   = fssm->fssm_Flags;
                    out->lowcyl  = env[ENV_LOWCYL];
                    out->highcyl = env[ENV_UPPERCYL];
                    out->memtype = env[ENV_TABLESIZE] >= ENV_MEMBUFTYPE ? env[ENV_MEMBUFTYPE] : MEMF_PUBLIC;
                    out->mask    = env[ENV_TABLESIZE] >= ENV_MASK ? env[ENV_MASK] : 0xFFFFFFFEUL;
                    ok = 1;
                }
            }
        }
    }
    return ok;
}

/* ---- block I/O callbacks for rdbcore ------------------------------ */

static int do_xfer(struct IOStdReq *io, UWORD cmd, ULONG blk, ULONG bytes, void *buf)
{
    if (bytes == 0 || blk > 0xFFFFFFFFUL / bytes - 1)
        return 1;                       /* would overflow 32-bit offset */
    io->io_Command = cmd;
    io->io_Data    = buf;
    io->io_Length  = bytes;
    io->io_Offset  = blk * bytes;
    if (DoIO((struct IORequest *)io) != 0)
        return 1;
    return io->io_Actual != bytes;
}

static int amiga_read(void *ctx, rdb_u32 blk, rdb_u32 bytes, void *buf)
{
    return do_xfer(((struct amigadev *)ctx)->io, CMD_READ, blk, bytes, buf);
}

static int amiga_write(void *ctx, rdb_u32 blk, rdb_u32 bytes, void *buf)
{
    struct IOStdReq *io = ((struct amigadev *)ctx)->io;
    if (do_xfer(io, CMD_WRITE, blk, bytes, buf))
        return 1;
    io->io_Command = CMD_UPDATE;        /* flush any write cache */
    io->io_Length  = 0;
    DoIO((struct IORequest *)io);
    return 0;
}

static ULONG get_sector_size(struct IOStdReq *io)
{
    struct geometry dg;

    /* TD_GETGEOMETRY arrived with 2.0; don't send unknown commands to
       old 1.3-era drivers, just assume 512-byte sectors there. */
    if (exec_version() < 36)
        return 512;
    memset(&dg, 0, sizeof(dg));
    io->io_Command = CMD_GETGEOMETRY;
    io->io_Data    = &dg;
    io->io_Length  = sizeof(dg);
    if (DoIO((struct IORequest *)io) == 0 && dg.SectorSize >= 256 &&
        dg.SectorSize <= RDB_MAX_BLOCKBYTES)
        return dg.SectorSize;
    return 512;
}

/* Port / IORequest creation done by hand: CreateMsgPort/CreateIORequest
   are V36+, and this avoids depending on amiga.lib's CreatePort/CreateExtIO. */
static struct MsgPort *make_port(void)
{
    struct MsgPort *mp;
    LONG sig = AllocSignal(-1);

    if (sig == -1)
        return NULL;
    if (!(mp = AllocMem(sizeof(*mp), MEMF_PUBLIC | MEMF_CLEAR))) {
        FreeSignal(sig);
        return NULL;
    }
    mp->mp_Node.ln_Type = NT_MSGPORT;
    mp->mp_Flags        = PA_SIGNAL;
    mp->mp_SigBit       = (UBYTE)sig;
    mp->mp_SigTask      = FindTask(NULL);
    mp->mp_MsgList.lh_Head     = (struct Node *)&mp->mp_MsgList.lh_Tail;
    mp->mp_MsgList.lh_Tail     = NULL;
    mp->mp_MsgList.lh_TailPred = (struct Node *)&mp->mp_MsgList.lh_Head;
    return mp;
}

static void free_port(struct MsgPort *mp)
{
    FreeSignal(mp->mp_SigBit);
    FreeMem(mp, sizeof(*mp));
}

static struct IOStdReq *make_io(struct MsgPort *mp)
{
    struct IOStdReq *io = AllocMem(sizeof(struct IOExtTD), MEMF_PUBLIC | MEMF_CLEAR);
    if (io) {
        io->io_Message.mn_Node.ln_Type = NT_REPLYMSG;
        io->io_Message.mn_ReplyPort    = mp;
        io->io_Message.mn_Length       = sizeof(struct IOExtTD);
    }
    return io;
}

static void close_dev(struct amigadev *ad)
{
    if (ad->open)  CloseDevice((struct IORequest *)ad->io);
    if (ad->io)    FreeMem(ad->io, sizeof(struct IOExtTD));
    if (ad->port)  free_port(ad->port);
    memset(ad, 0, sizeof(*ad));
}

static int open_dev(struct amigadev *ad, const struct dosinfo *di)
{
    memset(ad, 0, sizeof(*ad));
    if (!(ad->port = make_port()))
        return 0;
    if (!(ad->io = make_io(ad->port)))
        { close_dev(ad); return 0; }
    if (OpenDevice((STRPTR)di->devname, di->unit, (struct IORequest *)ad->io, di->flags) != 0)
        { close_dev(ad); return 0; }
    ad->open = 1;
    return 1;
}

/* DMA-safe buffer, honouring the partition's BufMemType and Mask */
static unsigned char *alloc_buf(const struct dosinfo *di)
{
    ULONG size = 2 * RDB_MAX_BLOCKBYTES;
    unsigned char *b = AllocMem(size, di->memtype | MEMF_PUBLIC);
    if (b && ((ULONG)b & ~di->mask) != 0) {
        FreeMem(b, size);
        b = AllocMem(size, MEMF_CHIP | MEMF_PUBLIC);
    }
    if (!b)
        b = AllocMem(size, MEMF_PUBLIC);
    return b;
}

static void dostype_str(ULONG t, char *s)
{
    int i;
    for (i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)(t >> (24 - 8 * i));
        if (c >= 32 && c < 127) *s++ = c;
        else { *s++ = '\\'; *s++ = (char)('0' + (c & 7)); }
    }
    *s = 0;
}

static void list_parts(const struct dosinfo *di, struct rdb_part *p, int n)
{
    int i, best = -1;
    char dt[12], od[12];

    for (i = 0; i < n; i++)
        if ((p[i].flags & RDB_PBF_BOOTABLE) && (best < 0 || p[i].bootpri > p[best].bootpri))
            best = i;

    printf("\n%s unit %lu:\n", di->devname, (unsigned long)di->unit);
    printf("  Name       Boot  Pri   Cylinders          RDB type  On disk\n");
    for (i = 0; i < n; i++) {
        dostype_str(p[i].dostype, dt);
        if (p[i].ondisk_ok) dostype_str(p[i].ondisk, od);
        else strcpy(od, "?");
        printf("  %-10s %-4s %4ld   %7lu - %-7lu  %-8s  %-8s%s%s\n",
               p[i].name,
               (p[i].flags & RDB_PBF_BOOTABLE) ? "yes" : "no",
               (long)p[i].bootpri,
               (unsigned long)p[i].lowcyl, (unsigned long)p[i].highcyl,
               dt, od,
               (p[i].ondisk_ok && p[i].ondisk != p[i].dostype) ? " MISMATCH" : "",
               i == best ? " <- boots first" : "");
    }
    for (i = 0; i < n; i++)
        if (p[i].ondisk_ok && p[i].ondisk != p[i].dostype) {
            printf("  MISMATCH: the partition was formatted as a different type than the\n"
                   "  RDB says. Changing the type in HDToolBox does not reformat it.\n");
            break;
        }
}

/* Process one item. Returns RETURN_OK / RETURN_ERROR / RETURN_FAIL,
 * sets *changed if a write happened (or would happen with TEST). */
static int process(struct item *it, int dolist, int test, int *changed)
{
    struct dosinfo   di;
    struct amigadev  ad;
    struct rdb_dev   d;
    static struct rdb_part parts[RDB_MAX_PARTS];   /* static: startup-sequence stack is small */
    unsigned char   *buf;
    int n = 0, i, err, rc = RETURN_OK, match = -1;

    if (!find_dosdev(it->name, &di)) {
        printf("RDBBootPri: %s: is not a mounted partition or volume\n", it->name);
        return RETURN_ERROR;
    }
    if (!open_dev(&ad, &di)) {
        printf("RDBBootPri: %s: cannot open %s unit %lu\n",
               it->name, di.devname, (unsigned long)di.unit);
        return RETURN_FAIL;
    }
    if (!(buf = alloc_buf(&di))) {
        close_dev(&ad);
        printf("RDBBootPri: out of memory\n");
        return RETURN_FAIL;
    }

    memset(&d, 0, sizeof(d));
    d.ctx = &ad;
    d.read = amiga_read;
    d.write = amiga_write;
    d.buf = buf;
    d.sectorbytes = get_sector_size(ad.io);

    if ((err = rdb_find(&d)) != RDBE_OK || (err = rdb_scan(&d, parts, RDB_MAX_PARTS, &n)) != RDBE_OK) {
        printf("RDBBootPri: %s (%s unit %lu): %s\n", it->name, di.devname,
               (unsigned long)di.unit, rdb_errstr(err));
        rc = RETURN_FAIL;
        goto done;
    }

    if (it->set) {
        /* Match by cylinder range: robust even if DOS renamed the device */
        for (i = 0; i < n; i++)
            if (parts[i].lowcyl == di.lowcyl && parts[i].highcyl == di.highcyl)
                { match = i; break; }

        if (match < 0) {
            printf("RDBBootPri: %s: %s\n", it->name, rdb_errstr(RDBE_NOTFOUND));
            rc = RETURN_ERROR;
            goto done;
        }
        if (!di.byvolume && stricmp_(parts[match].name, it->name) != 0)
            INFO(("RDBBootPri: note: %s is called %s in the RDB\n", it->name, parts[match].name));
        if (!(parts[match].flags & RDB_PBF_BOOTABLE))
            printf("RDBBootPri: warning: %s is not marked bootable, priority has no effect\n", it->name);

        if (parts[match].bootpri == it->pri) {
            INFO(("%s: boot priority already %ld\n", it->name, (long)it->pri));
        } else if (test) {
            INFO(("%s: would change boot priority %ld -> %ld (TEST, nothing written)\n",
                  it->name, (long)parts[match].bootpri, (long)it->pri));
            *changed = 1;
        } else {
            err = rdb_set_bootpri(&d, parts[match].block, it->pri);
            if (err != RDBE_OK) {
                printf("RDBBootPri: %s: write failed: %s\n", it->name, rdb_errstr(err));
                rc = RETURN_FAIL;
                goto done;
            }
            INFO(("%s: boot priority %ld -> %ld\n", it->name,
                  (long)parts[match].bootpri, (long)it->pri));
            parts[match].bootpri = it->pri;
            *changed = 1;
        }
    }

    if (dolist)
        list_parts(&di, parts, n);

done:
    FreeMem(buf, 2 * RDB_MAX_BLOCKBYTES);
    close_dev(&ad);
    return rc;
}

/* Reboot, without needing compiler-specific inline asm or 2.0 prototypes.
 *
 * 2.0+: call exec ColdReboot() (LVO -726) - the only safe way on machines
 *       with MMU/ROM remapping or 040/060 CPUs:
 *          movea.l 4.w,a6
 *          jmp     -726(a6)
 *       This stub lives in the program's data hunk; LoadSeg flushes the
 *       CPU caches after loading, so it's safe to execute.
 *
 * 1.3:  Commodore's documented reset sequence, entered via Supervisor()
 *       (LVO -30). RESET and JMP must share one longword so the JMP is
 *       already prefetched when RESET drops the bus and the ROM overlay
 *       appears at $0. It's copied to AllocMem'd memory (8-byte aligned):
 *        0  movea.l 4.w,a6
 *        4  lea     16(pc),a5      ; -> offset 16
 *        8  jsr     -30(a6)        ; Supervisor(a5)
 *       12  nop
 *       14  nop
 *       16  lea     2.w,a0
 *       20  reset                  ; offsets 20-23: one longword
 *       22  jmp     (a0)
 */
typedef void (*voidfn)(void);

static const UWORD coldreboot_stub[4] = {
    0x2C78, 0x0004,             /* movea.l 4.w,a6  */
    0x4EEE, 0xFD2A              /* jmp -726(a6)    */
};

static const UWORD reset13_stub[12] = {
    0x2C78, 0x0004,             /* movea.l 4.w,a6  */
    0x4BFA, 0x000A,             /* lea 16(pc),a5   */
    0x4EAE, 0xFFE2,             /* jsr -30(a6)     */
    0x4E71, 0x4E71,             /* nop, nop        */
    0x41F8, 0x0002,             /* lea 2.w,a0      */
    0x4E70, 0x4ED0              /* reset, jmp (a0) */
};

static void do_reboot(void)
{
    UWORD *code;

    if (exec_version() >= 36)
        ((voidfn)(void *)coldreboot_stub)();

    code = AllocMem(sizeof(reset13_stub), MEMF_CHIP | MEMF_PUBLIC);
    if (code) {
        memcpy(code, reset13_stub, sizeof(reset13_stub));
        ((voidfn)(void *)code)();
    }
    printf("RDBBootPri: reboot failed - please reset manually\n");
}

static void usage(void)
{
    printf("%s\n", version + 6);
    printf("Usage: RDBBootPri <drive>=<pri> [<drive>=<pri> ...] [LIST] [TEST] [REBOOT] [QUIET]\n"
           "       RDBBootPri <drive>@<exec> [<drive>@<exec> ...] [TEST] [REBOOT] [QUIET]\n"
           "       RDBBootPri <drive> LIST\n\n"
           "  e.g. RDBBootPri DH1=2 DH0=0 REBOOT\n"
           "       RDBBootPri WB1.3@34 WB3.0@39 WB3.1@40 REBOOT\n"
           "       (boots the one with the highest exec version the ROM has)\n\n"
           "  <drive> device (DH0) or volume name (WB3.1)\n"
           "  <pri>   -128..127, highest bootable partition boots first\n"
           "          (floppies boot at 5, so keep hard disks below 5)\n"
           "  LIST    show partitions on the named drive(s)\n"
           "  TEST    dry run, write nothing\n"
           "  REBOOT  reboot afterwards, only if something changed\n"
           "  QUIET   only print errors\n"
           "Returns 0 if changed, 5 (WARN) if nothing needed changing.\n");
}

static void copy_name(char *dst, const char *src, size_t len)
{
    if (len > 30) len = 30;
    memcpy(dst, src, len);
    dst[len] = 0;
    if (len && dst[len - 1] == ':')
        dst[len - 1] = 0;
}

int main(int argc, char **argv)
{
    struct item items[MAX_ITEMS];
    int nitems = 0, nset = 0, i;
    int dolist = 0, test = 0, reboot = 0, changed = 0, rc = RETURN_OK, r;

    (void)version;

    if (argc < 2) { usage(); return RETURN_ERROR; }

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *eq = strchr(a, '=');
        const char *at = strchr(a, '@');

        if (!strcmp(a, "?") || !stricmp_(a, "HELP"))  { usage(); return RETURN_OK; }
        else if (!stricmp_(a, "LIST"))                  dolist = 1;
        else if (!stricmp_(a, "TEST") || !stricmp_(a, "DRYRUN")) test = 1;
        else if (!stricmp_(a, "REBOOT"))                reboot = 1;
        else if (!stricmp_(a, "QUIET"))                 quiet = 1;
        else {
            char *end;
            long v;
            if (nitems >= MAX_ITEMS) {
                printf("RDBBootPri: too many arguments\n");
                return RETURN_ERROR;
            }
            items[nitems].kick = 0;
            if (at && !eq) {
                /* WB3.1@40: candidate for "pick by Kickstart version" */
                if (at == a || at[1] == 0) {
                    printf("RDBBootPri: bad argument '%s'\n", a);
                    return RETURN_ERROR;
                }
                v = strtol(at + 1, &end, 10);
                if (*end != 0 || v < 30 || v > 255) {
                    printf("RDBBootPri: exec version in '%s' must be 30..255\n", a);
                    return RETURN_ERROR;
                }
                copy_name(items[nitems].name, a, (size_t)(at - a));
                items[nitems].kick = (int)v;
                items[nitems].pri = 0;
                items[nitems].set = 1;
                nset++;
            } else if (eq) {
                if (eq == a || eq[1] == 0) {
                    printf("RDBBootPri: bad argument '%s'\n", a);
                    return RETURN_ERROR;
                }
                v = strtol(eq + 1, &end, 10);
                if (*end != 0 || v < -128 || v > 127) {
                    printf("RDBBootPri: priority in '%s' must be -128..127\n", a);
                    return RETURN_ERROR;
                }
                copy_name(items[nitems].name, a, (size_t)(eq - a));
                items[nitems].pri = v;
                items[nitems].set = 1;
                nset++;
            } else {
                copy_name(items[nitems].name, a, strlen(a));
                items[nitems].pri = 0;
                items[nitems].set = 0;
            }
            if (items[nitems].name[0] == 0) {
                printf("RDBBootPri: bad argument '%s'\n", a);
                return RETURN_ERROR;
            }
            nitems++;
        }
    }

    if (nitems == 0) { usage(); return RETURN_ERROR; }

    /* Pick by Kickstart version: of the NAME@VER partitions, the one with
       the highest VER not above the running exec version gets priority 1,
       the others 0. */
    {
        int best = -1, exec = exec_version();
        for (i = 0; i < nitems; i++)
            if (items[i].kick && items[i].kick <= exec &&
                (best < 0 || items[i].kick > items[best].kick))
                best = i;
        for (i = 0; i < nitems; i++)
            if (items[i].kick && best < 0) {
                printf("RDBBootPri: no partition is listed for exec V%d (Kickstart too old)\n", exec);
                return RETURN_ERROR;
            }
        if (best >= 0) {
            items[best].pri = 1;
            INFO(("Kickstart exec V%d: %s should boot\n", exec, items[best].name));
        }
    }
    if (nset == 0 && !dolist) dolist = 1;     /* "RDBBootPri DH0" just lists */

    /* Set all priorities first; LIST once per item afterwards so it
       shows the final state. */
    for (i = 0; i < nitems; i++) {
        if (!items[i].set) continue;
        r = process(&items[i], 0, test, &changed);
        if (r > rc) rc = r;
        if (r >= RETURN_FAIL) break;          /* don't keep writing after an I/O error */
    }
    if (dolist && rc < RETURN_FAIL) {
        static struct dosinfo seen[MAX_ITEMS];
        int nseen = 0, j;
        for (i = 0; i < nitems; i++) {
            int dummy = 0, dup = 0;
            struct item li = items[i];
            struct dosinfo di;

            /* List each physical drive only once */
            if (find_dosdev(li.name, &di)) {
                for (j = 0; j < nseen; j++)
                    if (seen[j].unit == di.unit && !strcmp(seen[j].devname, di.devname))
                        dup = 1;
                if (dup) continue;
                seen[nseen++] = di;
            }
            li.set = 0;
            r = process(&li, 1, 1, &dummy);
            if (r > rc) rc = r;
        }
    }

    if (rc != RETURN_OK)
        return rc;
    if (nset && !changed)
        return RETURN_WARN;

    if (reboot && changed && !test) {
        INFO(("Rebooting...\n"));
        fflush(stdout);
        Delay(100);          /* 2s: let filesystems flush pending writes */
        do_reboot();
    }
    return RETURN_OK;
}
