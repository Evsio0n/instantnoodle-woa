/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Files of the phone's modem_a partition, read only: the SDX55's boot loader and
 * images ("image/sdx55m/sbl1.mbn"), the phone's own, of the version its other firmware expects. Port of the XNU path's
 * fat_mount / fat_lookup / fat_read (instantnoodle_cell.c), with the FAT's entries checked before they are followed.
 */
#include "mdm.h"
#include "mdm_fat.h"

static int dev_read(struct mdm_fat *f, uint64_t offset, void *dst, uint32_t length)
{
    if (offset + length > f->p->part_bytes[f->part])
        return EINVAL;
    return f->p->part_read(f->p->ctx, f->part, offset, dst, length);
}

static uint16_t get_le16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }

static uint32_t get_le32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

void mdm_fat_unmount(struct mdm_fat *f)
{
    if (f->table)
        f->p->free(f->p->ctx, f->table, f->table_bytes);
    if (f->dir)
        f->p->free(f->p->ctx, f->dir, f->dir_bytes);
    f->table = NULL;
    f->dir = NULL;
}

int mdm_fat_mount(struct mdm_fat *f, const struct mdm_platform *p, unsigned part)
{
    uint8_t b[512];
    uint32_t bps, spc, reserved, nfats, root_entries, fatsz, sectors, data_sectors;
    int e;

    memset(f, 0, sizeof(*f));
    f->p = p;
    f->part = part;
    if (p->part_bytes[part] < sizeof(b))
        return ENODEV;
    e = dev_read(f, 0, b, sizeof(b));
    if (e)
        return e;
    bps = get_le16(b + 11);
    spc = b[13];
    reserved = get_le16(b + 14);
    nfats = b[16];
    root_entries = get_le16(b + 17);
    fatsz = get_le16(b + 22);
    sectors = get_le16(b + 19) ? get_le16(b + 19) : get_le32(b + 32);
    /* (UFS: 4096-byte sectors on this phone) */
    if (bps < 512 || bps > 4096 || (bps & (bps - 1)) || spc == 0 || (spc & (spc - 1)) || reserved == 0 || nfats == 0 ||
        root_entries == 0 || fatsz == 0 || b[510] != 0x55 || b[511] != 0xaa || memcmp(b + 54, "FAT16", 5) != 0) {
        mdm_say(
            p,
            "fat: not the FAT16 volume this reads (%u bytes a sector, %u a cluster, %u root entries, FAT %u sectors)",
            bps, spc, root_entries, fatsz);
        return EINVAL;
    }
    f->cluster_bytes = spc * bps;
    f->root_offset = ((uint64_t)reserved + (uint64_t)nfats * fatsz) * bps;
    f->root_bytes = root_entries * 32u;
    f->data_offset = f->root_offset + (f->root_bytes + bps - 1) / bps * bps;
    if ((uint64_t)sectors * bps > p->part_bytes[part] || f->data_offset >= (uint64_t)sectors * bps) {
        mdm_say(p, "fat: the volume (%u sectors) does not fit its partition (%llu bytes)", sectors,
                (unsigned long long)p->part_bytes[part]);
        return EINVAL;
    }
    data_sectors = sectors - (uint32_t)(f->data_offset / bps);
    f->clusters = data_sectors / spc;
    f->table_bytes = fatsz * bps;
    if (f->clusters + 2 > f->table_bytes / 2) {
        mdm_say(p, "fat: %u clusters but a FAT of %u entries", f->clusters, f->table_bytes / 2);
        return EINVAL;
    }
    f->dir_bytes = f->cluster_bytes > f->root_bytes ? f->cluster_bytes : f->root_bytes;
    f->table = p->alloc(p->ctx, f->table_bytes);
    f->dir = p->alloc(p->ctx, f->dir_bytes);
    if (!f->table || !f->dir) {
        mdm_fat_unmount(f);
        return ENOMEM;
    }
    e = dev_read(f, (uint64_t)reserved * bps, f->table, f->table_bytes);
    if (e) {
        mdm_fat_unmount(f);
        return e;
    }
    mdm_say(p, "fat: FAT16, %u-byte clusters, %u clusters, root at %llu, data at %llu", f->cluster_bytes, f->clusters,
            (unsigned long long)f->root_offset, (unsigned long long)f->data_offset);
    return 0;
}

static bool cluster_ok(const struct mdm_fat *f, uint32_t c) { return c >= 2 && c < f->clusters + 2; }

/* The next cluster of a chain; 0 at its end or when the table is broken. */
static uint32_t next_cluster(const struct mdm_fat *f, uint32_t c)
{
    uint32_t n = f->table[c];
    return cluster_ok(f, n) ? n : 0;
}

static char to_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool same_name(const char *a, const char *b)
{
    while (*a && to_lower(*a) == to_lower(*b))
        a++, b++;
    return to_lower(*a) == to_lower(*b);
}

/* Entry `want` of a directory (cluster 0: the root); long names assembled (their ASCII part), case ignored. */
static int find_entry(struct mdm_fat *f, uint32_t dir, const char *want, uint32_t *first, uint32_t *size, bool *is_dir)
{
    static const uint8_t slots[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    char longname[260];
    bool have_long = false;
    uint32_t c = dir, hops = 0;

    for (;;) {
        uint32_t bytes = dir == 0 ? f->root_bytes : f->cluster_bytes;
        uint64_t at = dir == 0 ? f->root_offset : f->data_offset + (uint64_t)(c - 2) * f->cluster_bytes;
        int e = dev_read(f, at, f->dir, bytes);
        if (e)
            return e;
        for (uint32_t i = 0; i < bytes; i += 32) {
            const uint8_t *d = f->dir + i;
            if (d[0] == 0)
                return ENOENT_MDM;
            if (d[0] == 0xe5) {
                have_long = false;
                continue;
            }
            if (d[11] == 0x0f) {
                unsigned order = (d[0] & 0x1fu);
                if (order == 0 || order > 20) {
                    have_long = false;
                    continue;
                }
                if (d[0] & 0x40) {
                    memset(longname, 0, sizeof(longname));
                    have_long = true;
                }
                for (unsigned k = 0; k < 13 && have_long; k++) {
                    unsigned pos = (order - 1) * 13 + k;
                    if (d[slots[k]] == 0 && d[slots[k] + 1] == 0)
                        break;
                    if (pos < sizeof(longname) - 1)
                        longname[pos] = d[slots[k] + 1] ? '?' : (char)d[slots[k]];
                }
                continue;
            }
            if (d[11] & 0x08) {
                have_long = false;
                continue;
            }
            {
                char shortname[13];
                unsigned n = 0;
                for (unsigned k = 0; k < 8 && d[k] != ' '; k++)
                    shortname[n++] = (char)d[k];
                if (d[8] != ' ') {
                    shortname[n++] = '.';
                    for (unsigned k = 8; k < 11 && d[k] != ' '; k++)
                        shortname[n++] = (char)d[k];
                }
                shortname[n] = 0;
                if ((have_long && same_name(longname, want)) || same_name(shortname, want)) {
                    *first = get_le16(d + 26);
                    *size = get_le32(d + 28);
                    *is_dir = (d[11] & 0x10) != 0;
                    return 0;
                }
                have_long = false;
            }
        }
        if (dir == 0)
            return ENOENT_MDM;
        c = next_cluster(f, c);
        if (c == 0 || ++hops > f->clusters)
            return ENOENT_MDM;
    }
}

int mdm_fat_open(struct mdm_fat *f, const char *path, struct mdm_file *out)
{
    uint32_t dir = 0, first = 0, size = 0;
    bool is_dir = true;

    for (;;) {
        char part[64];
        size_t n = 0;
        int e;
        while (path[n] && path[n] != '/')
            n++;
        if (n == 0 || n >= sizeof(part))
            return EINVAL;
        memcpy(part, path, n);
        part[n] = 0;
        e = find_entry(f, dir, part, &first, &size, &is_dir);
        if (e) {
            mdm_say(f->p, "fat: no \"%s\"", part);
            return e;
        }
        if (path[n] == 0)
            break;
        if (!is_dir || !cluster_ok(f, first))
            return EINVAL;
        dir = first;
        path += n + 1;
    }
    if (is_dir || (size && !cluster_ok(f, first)))
        return EINVAL;
    out->first = first;
    out->size = size;
    out->at_cluster = first;
    out->at_index = 0;
    return 0;
}

/* `length` bytes of the file from `offset`; runs of consecutive clusters read at once. 0 or an errno. */
int mdm_fat_read(struct mdm_fat *f, struct mdm_file *file, uint64_t offset, void *dst, uint32_t length)
{
    uint8_t *out = dst;
    uint32_t index, c;

    if (offset > file->size || length > file->size - offset)
        return EINVAL;
    if (length == 0)
        return 0;
    index = (uint32_t)(offset / f->cluster_bytes);
    if (index >= file->at_index && file->at_cluster) {
        c = file->at_cluster;
        index -= file->at_index;
    } else {
        c = file->first;
    }
    for (uint32_t k = 0; k < index; k++) {
        c = next_cluster(f, c);
        if (c == 0)
            return EIO;
    }
    file->at_cluster = c;
    file->at_index = (uint32_t)(offset / f->cluster_bytes);
    offset %= f->cluster_bytes;
    while (length) {
        uint32_t run = 1, take;
        int e;
        while ((uint64_t)run * f->cluster_bytes < offset + length && next_cluster(f, c + run - 1) == c + run)
            run++;
        take = (uint64_t)run * f->cluster_bytes - offset < length
                   ? (uint32_t)((uint64_t)run * f->cluster_bytes - offset)
                   : length;
        e = dev_read(f, f->data_offset + (uint64_t)(c - 2) * f->cluster_bytes + offset, out, take);
        if (e)
            return e;
        out += take;
        length -= take;
        offset = 0;
        if (length) {
            c = next_cluster(f, c + run - 1);
            if (c == 0)
                return EIO;
            file->at_cluster = c;
            file->at_index += run;
        }
    }
    return 0;
}
