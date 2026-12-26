/* SPDX-License-Identifier: MIT */
/* Read only, no journal replay. Walk ext2/3 block maps or ext4 extents via
   the caller's partition reader and build WLAN.PROVISION from wlan_mac.bin.
   See the ext4 on-disk format for the superblock at byte 1024, group descriptors,
   extent header magic 0xF30A and ext4_dir_entry_2. */
#include "persist_ext4.h"

typedef struct {
    p4_read_fn rd;
    void *ctx;
    p4_u64 part_len;
    p4_u32 bs, ipg, isz, dsz, inodes, incompat;
    p4_u64 gdt;       /* byte offset of the group descriptor table */
    p4_u8 *blk, *ext; /* scratch: one directory/data block, one extent-tree node */
} p4_fs;

static p4_u16 le16(const p4_u8 *p) { return (p4_u16)(p[0] | p[1] << 8); }

static p4_u32 le32(const p4_u8 *p)
{
    return (p4_u32)p[0] | (p4_u32)p[1] << 8 | (p4_u32)p[2] << 16 | (p4_u32)p[3] << 24;
}

static int p4_same_bytes(const p4_u8 *a, const char *b, p4_u32 n)
{
    for (p4_u32 i = 0; i < n; i++)
        if (a[i] != (p4_u8)b[i])
            return 0;
    return 1;
}

static int fs_read(p4_fs *f, p4_u64 off, void *buf, p4_u32 len)
{
    if (len > P4_BLOCK_MAX || off > f->part_len || len > f->part_len - off)
        return P4_E_RANGE;
    return f->rd(f->ctx, off, buf, len) ? P4_E_IO : 0;
}

static int read_inode(p4_fs *f, p4_u32 n, p4_u8 *ino /* 256 */)
{
    p4_u8 gd[64];
    p4_u32 g, i, take;
    p4_u64 table;
    int r;
    if (n == 0 || n > f->inodes)
        return P4_E_INODE;
    g = (n - 1) / f->ipg;
    i = (n - 1) % f->ipg;
    if ((r = fs_read(f, f->gdt + (p4_u64)g * f->dsz, gd, f->dsz)))
        return r;
    table = le32(gd + 8);
    if ((f->incompat & 0x80) && f->dsz >= 64)
        table |= (p4_u64)le32(gd + 0x28) << 32;
    take = f->isz < 256 ? f->isz : 256;
    for (p4_u32 k = take; k < 256; k++)
        ino[k] = 0;
    return fs_read(f, table * f->bs + (p4_u64)i * f->isz, ino, take);
}

/* Logical block -> physical block. 0 = mapped, 1 = hole (reads as zeros), < 0 = error. */
static int map_block(p4_fs *f, const p4_u8 *ino, p4_u32 lblk, p4_u64 *pblk)
{
    if (le32(ino + 0x20) & 0x80000) { /* EXT4_EXTENTS_FL */
        const p4_u8 *node = ino + 0x28;
        p4_u32 nodelen = 60;
        for (int level = 0; level < 8; level++) {
            p4_u16 n = le16(node + 2), depth = le16(node + 6);
            const p4_u8 *pick = 0;
            if (le16(node) != 0xF30A || 12u + 12u * n > nodelen)
                return P4_E_EXTENT;
            if (depth == 0) {
                for (p4_u16 i = 0; i < n; i++) {
                    const p4_u8 *e = node + 12 + 12 * i;
                    p4_u32 start = le32(e), len = le16(e + 4), uninit = len > 32768;
                    if (uninit)
                        len -= 32768;
                    if (lblk >= start && lblk - start < len) {
                        if (uninit) {
                            *pblk = 0;
                            return 1;
                        }
                        *pblk = ((p4_u64)le16(e + 6) << 32 | le32(e + 8)) + (lblk - start);
                        return 0;
                    }
                }
                *pblk = 0;
                return 1;
            }
            for (p4_u16 i = 0; i < n; i++) {
                const p4_u8 *e = node + 12 + 12 * i;
                if (le32(e) <= lblk)
                    pick = e;
                else
                    break;
            }
            if (!pick) {
                *pblk = 0;
                return 1;
            }
            {
                p4_u64 child = (p4_u64)le16(pick + 8) << 32 | le32(pick + 4);
                int r = fs_read(f, child * f->bs, f->ext, f->bs);
                if (r)
                    return r;
            }
            node = f->ext;
            nodelen = f->bs;
        }
        return P4_E_EXTENT;
    } else { /* ext2/3 block map: direct, single and double indirect */
        const p4_u8 *b = ino + 0x28;
        p4_u32 per = f->bs / 4, ind;
        p4_u8 w[4];
        int r;
        if (lblk < 12) {
            *pblk = le32(b + 4 * lblk);
            return *pblk ? 0 : 1;
        }
        lblk -= 12;
        if (lblk < per) {
            if (!(ind = le32(b + 48))) {
                *pblk = 0;
                return 1;
            }
        } else {
            lblk -= per;
            if (lblk / per >= per)
                return P4_E_BLOCKMAP;
            if (!(ind = le32(b + 52))) {
                *pblk = 0;
                return 1;
            }
            if ((r = fs_read(f, (p4_u64)ind * f->bs + 4u * (lblk / per), w, 4)))
                return r;
            if (!(ind = le32(w))) {
                *pblk = 0;
                return 1;
            }
            lblk %= per;
        }
        if ((r = fs_read(f, (p4_u64)ind * f->bs + 4u * lblk, w, 4)))
            return r;
        *pblk = le32(w);
        return *pblk ? 0 : 1;
    }
}

static p4_u64 inode_size(const p4_u8 *ino) { return le32(ino + 4) | (p4_u64)le32(ino + 0x6C) << 32; }

static int dir_lookup(p4_fs *f, p4_u32 dir, const char *name, p4_u32 namelen, p4_u32 *found)
{
    p4_u8 ino[256];
    p4_u64 size;
    p4_u32 nblk;
    int r;
    if ((r = read_inode(f, dir, ino)))
        return r;
    if ((le16(ino) & 0xF000) != 0x4000)
        return P4_E_NOTDIR;
    if (le32(ino + 0x20) & 0x10000000)
        return P4_E_FEATURE; /* inline-data directory */
    size = inode_size(ino);
    if (size > 16u << 20)
        return P4_E_TOOBIG;
    nblk = (p4_u32)((size + f->bs - 1) / f->bs);
    for (p4_u32 lb = 0; lb < nblk; lb++) {
        p4_u64 pb;
        p4_u32 pos = 0;
        if ((r = map_block(f, ino, lb, &pb)) < 0)
            return r;
        if (r == 1)
            continue;
        if ((r = fs_read(f, pb * f->bs, f->blk, f->bs)))
            return r;
        while (pos + 8 <= f->bs) {
            p4_u32 inum = le32(f->blk + pos);
            p4_u16 rec = le16(f->blk + pos + 4);
            p4_u8 nl = f->blk[pos + 6];
            if (rec < 8 || pos + rec > f->bs || 8u + nl > rec)
                break;
            if (inum && nl == namelen && p4_same_bytes(f->blk + pos + 8, name, nl)) {
                *found = inum;
                return 0;
            }
            pos += rec;
        }
    }
    return P4_E_NOTFOUND;
}

int p4_read_file(p4_read_fn rd, void *ctx, p4_u64 part_len, const char *path, p4_u8 *out, p4_u32 outmax, p4_u32 *outlen,
                 p4_u8 *scratch)
{
    p4_fs f;
    p4_u8 sb[256], ino[256];
    p4_u32 cur = 2, log;
    p4_u64 size;
    int r;
    f.rd = rd;
    f.ctx = ctx;
    f.part_len = part_len;
    f.blk = scratch;
    f.ext = scratch + P4_BLOCK_MAX;
    f.bs = 1024;
    *outlen = 0;
    if ((r = fs_read(&f, 1024, sb, sizeof(sb))))
        return r;
    if (le16(sb + 0x38) != 0xEF53)
        return P4_E_MAGIC;
    log = le32(sb + 0x18);
    if (log > 2)
        return P4_E_FEATURE; /* block size above 4 KB */
    f.bs = 1024u << log;
    f.inodes = le32(sb + 0);
    f.ipg = le32(sb + 0x28);
    f.isz = le32(sb + 0x4C) >= 1 ? le16(sb + 0x58) : 128;
    f.incompat = le32(sb + 0x60);
    f.dsz = (f.incompat & 0x80) ? le16(sb + 0xFE) : 32;
    if (!f.ipg || f.isz < 128 || f.isz > f.bs || f.dsz < 32 || f.dsz > 64)
        return P4_E_FORMAT;
    if (f.incompat & (0x10 | 0x10000))
        return P4_E_FEATURE; /* meta_bg, encrypt */
    f.gdt = ((p4_u64)le32(sb + 0x14) + 1) * f.bs;
    while (*path) {
        p4_u32 n = 0;
        while (path[n] && path[n] != '/')
            n++;
        if (n == 0 || n > 255)
            return P4_E_FORMAT;
        if ((r = dir_lookup(&f, cur, path, n, &cur)))
            return r;
        path += n;
        if (*path == '/')
            path++;
    }
    if ((r = read_inode(&f, cur, ino)))
        return r;
    if ((le16(ino) & 0xF000) != 0x8000)
        return P4_E_NOTFILE;
    size = inode_size(ino);
    if (size > outmax)
        return P4_E_TOOBIG;
    if (le32(ino + 0x20) & 0x10000000) { /* inline data: only the part kept in i_block */
        if (size > 60)
            return P4_E_FEATURE;
        for (p4_u32 i = 0; i < (p4_u32)size; i++)
            out[i] = ino[0x28 + i];
        *outlen = (p4_u32)size;
        return 0;
    }
    for (p4_u32 done = 0, lb = 0; done < size; lb++) {
        p4_u64 pb;
        p4_u32 take = (p4_u32)(size - done < f.bs ? size - done : f.bs);
        if ((r = map_block(&f, ino, lb, &pb)) < 0)
            return r;
        if (r == 1) {
            for (p4_u32 i = 0; i < take; i++)
                out[done + i] = 0;
        } else {
            if ((r = fs_read(&f, pb * f.bs, f.blk, f.bs)))
                return r;
            for (p4_u32 i = 0; i < take; i++)
                out[done + i] = f.blk[i];
        }
        done += take;
    }
    *outlen = (p4_u32)size;
    return 0;
}

static int p4_hex_digit(p4_u8 c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int p4_is_unicast(const p4_u8 *m)
{
    int zero = 1, ff = 1;
    for (int i = 0; i < 6; i++) {
        if (m[i])
            zero = 0;
        if (m[i] != 0xFF)
            ff = 0;
    }
    return !zero && !ff && !(m[0] & 1);
}

int p4_wlan_provision(const p4_u8 *txt, p4_u32 len, p4_u8 *item, p4_u32 itemmax, p4_u32 *count)
{
    static const char key[] = "MacAddress=";
    p4_u8 mac[4][6];
    p4_u32 have = 0, pos = 0, n;
    *count = 0;
    while (pos < len) {
        p4_u32 end = pos;
        while (end < len && txt[end] != '\n')
            end++;
        /* "Intf" digit "MacAddress=" 12 hex */
        if (end - pos >= 4 + 1 + 11 + 12 && p4_same_bytes(txt + pos, "Intf", 4) && txt[pos + 4] >= '0' &&
            txt[pos + 4] <= '3' && p4_same_bytes(txt + pos + 5, key, 11)) {
            p4_u32 idx = (p4_u32)(txt[pos + 4] - '0');
            const p4_u8 *h = txt + pos + 16;
            int ok = 1;
            p4_u8 candidate[6];
            for (int b = 0; b < 6; b++) {
                int hi = p4_hex_digit(h[2 * b]), lo = p4_hex_digit(h[2 * b + 1]);
                if (hi < 0 || lo < 0) {
                    ok = 0;
                    break;
                }
                candidate[b] = (p4_u8)(hi << 4 | lo);
            }
            if (ok && p4_is_unicast(candidate)) {
                for (int b = 0; b < 6; b++)
                    mac[idx][b] = candidate[b];
                have |= 1u << idx;
            }
        }
        pos = end + 1;
    }
    if (!(have & 1))
        return P4_E_NOTFOUND;
    n = (have & 0xF) == 0xF ? 4 : 1;
    if (itemmax < 3 + 6 * n)
        return P4_E_TOOBIG;
    item[0] = 0;
    item[1] = 0;
    item[2] = (p4_u8)n;
    for (p4_u32 i = 0; i < n; i++)
        for (int b = 0; b < 6; b++)
            item[3 + 6 * i + b] = mac[i][b];
    *count = n;
    return (int)(3 + 6 * n);
}
