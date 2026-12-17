/* SPDX-License-Identifier: MIT */
/* persist_ext4.h -- read one small file from an ext2/3/4 partition (read-only, no journal replay), and turn the
   Android persist file qca6390/wlan_mac.bin into Qualcomm's DPP item QCOM\WLAN.PROVISION.
   Plain C with no OS calls, so op8dpp.sys and the Mac test (test_ext4.c) build the same file.
   Written 2026-12-09: every phone reads its own persist, nothing per-unit is copied. */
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

/* wlan_mac.bin lines "Intf<N>MacAddress=<12 hex digits>", N = 0..3, any order, "END" last.
   Builds WLAN.PROVISION as qcwlan6800sc81.sys get_macaddress_from_DPP (sub_140125920) reads it: byte 2 = count
   (1 or 4), MAC i at byte 3 + 6*i; bytes 0..1 are not read by qcwlan and stay 0. Count 4 when Intf0..3 are all
   valid unicast addresses, 1 when only Intf0 is. Returns the item length (9 or 27), or a negative error. */
int p4_wlan_provision(const p4_u8 *txt, p4_u32 len, p4_u8 *item, p4_u32 itemmax, p4_u32 *count);

#endif
