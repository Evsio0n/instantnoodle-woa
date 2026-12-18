/* SPDX-License-Identifier: MIT */
/* Read-only persist file lookup and conversion of wlan_mac.bin into a DPP item.
   The caller supplies partition reads, scratch space and output buffers. */
#ifndef PERSIST_EXT4_H
#define PERSIST_EXT4_H

typedef unsigned char p4_u8;
typedef unsigned short p4_u16;
typedef unsigned int p4_u32;
typedef unsigned long long p4_u64;

/* Read len bytes (len <= 4096) at byte offset off of the partition. Return 0 on success. */
typedef int (*p4_read_fn)(void *ctx, p4_u64 off, void *buf, p4_u32 len);

#define P4_BLOCK_MAX 4096u   /* block sizes up to 4 KB (Android persist uses 4 KB) */
#define P4_SCRATCH (2u * P4_BLOCK_MAX)

/* Errors (negative); 0 = success. */
#define P4_E_IO        (-1)
#define P4_E_RANGE     (-2)
#define P4_E_INODE     (-3)
#define P4_E_EXTENT    (-4)
#define P4_E_BLOCKMAP  (-5)
#define P4_E_NOTDIR    (-6)
#define P4_E_TOOBIG    (-7)
#define P4_E_NOTFOUND  (-8)
#define P4_E_MAGIC     (-9)
#define P4_E_FEATURE   (-10)
#define P4_E_NOTFILE   (-11)
#define P4_E_FORMAT    (-12)

/* path: components separated by '/', no leading '/'. scratch: P4_SCRATCH bytes owned by the caller. */
int p4_read_file(p4_read_fn rd, void *ctx, p4_u64 part_len, const char *path,
                 p4_u8 *out, p4_u32 outmax, p4_u32 *outlen, p4_u8 *scratch);

/* wlan_mac.bin lines "Intf<N>MacAddress=<12 hex digits>", N = 0..3 in any order.
   Builds WLAN.PROVISION as qcwlan6800sc81.sys get_macaddress_from_DPP (sub_140125920) reads it: byte 2 = count
   (1 or 4), MAC i at byte 3 + 6*i. Bytes 0..1 stay zero. Each valid unicast line sets a bit.
   Require bit 0 and report four addresses if all four bits are set, otherwise one.
   Returns the item length (9 or 27), or a negative error. */
int p4_wlan_provision(const p4_u8 *txt, p4_u32 len, p4_u8 *item, p4_u32 itemmax, p4_u32 *count);

#endif
