/* SPDX-License-Identifier: MIT */
/* mdm_sahara.c and mdm_qrtr.c against the modem's packets as the XNU path logged
 * them, with hk_mhi_send() replaced by a recorder. argv[1]: a copy of modem_a; argv[2]: a stand-in EFS partition.
 * D2 : mdm_tftp.c with the requests the modem sent XNU's server (runs 203852, 203245). */
#include "host.h"
#include "mdm_fat.h"
#include "mdm_sahara.h"
#include "mdm_qrtr.h"
#include "mdm_tftp.h"

static struct {
    unsigned ch;
    uint32_t n;
    uint8_t d[0x2100];
} sent[4096];

static unsigned nsent;
/* counting: large requests are only summed (bytes and an FNV-1a of them), not kept */
static int counting;
static uint64_t count_bytes, count_hash;

static uint64_t fnv(uint64_t h, const uint8_t *d, size_t n)
{
    while (n--)
        h = (h ^ *d++) * 0x100000001b3ull;
    return h;
}

int hk_mhi_send(struct hk_mhi *h, unsigned ch, const void *d, size_t n)
{
    if (counting) {
        CHECK(n <= 0x2000 && ch == 2);
        count_bytes += n;
        count_hash = fnv(count_hash, d, n);
        return 0;
    }
    CHECK(n <= 0x2000 && nsent < 4096);
    sent[nsent].ch = ch;
    sent[nsent].n = (uint32_t)n;
    memcpy(sent[nsent].d, d, n);
    nsent++;
    return 0;
}

static uint32_t w(unsigned i, unsigned k)
{
    uint32_t v;
    memcpy(&v, sent[i].d + 4 * k, 4);
    return v;
}

/* D2: a QRTR DATA datagram (version 2 header) from node 3 `port` to our TFTP port, fed to q */
static void tftp_in(struct mdm_qrtr *q, uint32_t port, const uint8_t *d, uint32_t n)
{
    static uint8_t pk[16 + 1100];
    uint8_t h[16] = {3, 1, 0, 0, 0, 0, 0, 0, 3, 0, (uint8_t)port, (uint8_t)(port >> 8), 1, 0, 0x02, 0x40};
    CHECK(n <= 1100);
    memcpy(h + 4, &n, 4);
    memcpy(pk, h, 16);
    memcpy(pk + 16, d, n);
    mdm_qrtr_packet(q, pk, 16 + n);
}

/* a request: opcode, name, "octet", then name/value pairs (NULL-ended) */
static void tftp_req(struct mdm_qrtr *q, uint32_t port, int op, const char *name, const char *const *opts)
{
    uint8_t d[512];
    uint32_t n = 2;
    d[0] = 0;
    d[1] = (uint8_t)op;
    memcpy(d + n, name, strlen(name) + 1);
    n += (uint32_t)strlen(name) + 1;
    memcpy(d + n, "octet", 6);
    n += 6;
    for (; opts && *opts; opts++) {
        memcpy(d + n, *opts, strlen(*opts) + 1);
        n += (uint32_t)strlen(*opts) + 1;
    }
    tftp_in(q, port, d, n);
}

static void tftp_op(struct mdm_qrtr *q, uint32_t port, int op, uint32_t block, const uint8_t *data, uint32_t n)
{
    uint8_t d[4 + 1100] = {0, (uint8_t)op, (uint8_t)(block >> 8), (uint8_t)block};
    if (n)
        memcpy(d + 4, data, n);
    tftp_in(q, port, d, 4 + n);
}

/* the payload of sent packet i (version 2 header) and its length */
static const uint8_t *pay(unsigned i, uint32_t *n)
{
    memcpy(n, sent[i].d + 4, 4);
    return sent[i].d + 16;
}

/* an OACK has option `name` with value `value` */
static bool oack_has(unsigned i, const char *name, uint32_t value)
{
    uint32_t n;
    const uint8_t *d = pay(i, &n);
    char want[32];
    snprintf(want, sizeof(want), "%u", value);
    if (n < 2 || d[1] != 6)
        return false;
    for (uint32_t at = 2; at < n;) {
        const char *k = (const char *)d + at, *v = k + strlen(k) + 1;
        if (!strcmp(k, name))
            return !strcmp(v, want);
        at = (uint32_t)(v + strlen(v) + 1 - (const char *)d);
    }
    return false;
}

static void feed_s(struct mdm_sahara *s, const uint32_t *words, unsigned count)
{
    mdm_sahara_packet(s, (const uint8_t *)words, 4 * count);
}

int main(int argc, char **argv)
{
    static struct mdm_fat fat;
    static struct mdm_sahara s;
    static struct mdm_qrtr q;
    struct hk_mhi *mhi = (struct hk_mhi *)&q; /* (never looked into by the recorder) */
    CHECK(argc == 3 && host_open_part(MDM_PART_MODEM, argv[1]) == 0 && host_open_part(MDM_PART_EFS1, argv[2]) == 0);
    host_quiet = 1;
    CHECK(mdm_fat_mount(&fat, &host_platform, MDM_PART_MODEM) == 0);
    mdm_sahara_init(&s, &host_platform, &fat, mhi);

    /* HELLO: version 2, compatible 1, packets 0x400, mode 0 -> HELLO_RESP 0x30 bytes {2, 0x30, 2, 1, 0, mode} */
    {
        uint32_t hello[12] = {1, 0x30, 2, 1, 0x400, 0};
        feed_s(&s, hello, 12);
    }
    CHECK(nsent == 1 && sent[0].ch == 2 && sent[0].n == 0x30 && w(0, 0) == 2 && w(0, 1) == 0x30 && w(0, 2) == 2 &&
          w(0, 3) == 1 && w(0, 4) == 0 && w(0, 5) == 0);

    /* READ_DATA of tz.mbn (25): 0x3001 bytes from 0x10 -> pieces of 0x2000 and 0x1001 with the file's bytes */
    {
        struct mdm_file f;
        uint8_t want[0x3001];
        uint32_t rd[5] = {3, 20, 25, 0x10, 0x3001};
        CHECK(mdm_fat_open(&fat, "image/sdx55m/tz.mbn", &f) == 0 &&
              mdm_fat_read(&fat, &f, 0x10, want, sizeof(want)) == 0);
        nsent = 0;
        feed_s(&s, rd, 5);
        CHECK(nsent == 2 && sent[0].n == 0x2000 && sent[1].n == 0x1001 && sent[0].ch == 2);
        CHECK(memcmp(sent[0].d, want, 0x2000) == 0 && memcmp(sent[1].d, want + 0x2000, 0x1001) == 0);
    }
    /* READ_DATA64 of mdmddr.mbn (34, 40 bytes) across its end: the rest is zeros */
    {
        uint32_t rd[8] = {18, 32, 34, 0, 32, 0, 16, 0};
        uint8_t want[8];
        struct mdm_file f;
        CHECK(mdm_fat_open(&fat, "image/sdx55m/mdmddr.mbn", &f) == 0 && mdm_fat_read(&fat, &f, 32, want, 8) == 0);
        nsent = 0;
        feed_s(&s, rd, 8);
        CHECK(nsent == 1 && sent[0].n == 16 && memcmp(sent[0].d, want, 8) == 0);
        for (int i = 8; i < 16; i++)
            CHECK(sent[0].d[i] == 0);
    }
    /* EFS image 16 from its partition, not from the 512-byte stub of the FAT */
    {
        uint8_t want[40];
        uint32_t rd[5] = {3, 20, 16, 0, 40};
        CHECK(host_part_read(NULL, MDM_PART_EFS1, 0, want, 40) == 0);
        nsent = 0;
        feed_s(&s, rd, 5);
        CHECK(nsent == 1 && sent[0].n == 40 && memcmp(sent[0].d, want, 40) == 0);
    }
    /* image 17's partition is absent: stopped, nothing sent */
    {
        uint32_t rd[5] = {3, 20, 17, 0, 40};
        nsent = 0;
        feed_s(&s, rd, 5);
        CHECK(nsent == 0 && s.done);
        s.done = false;
    }
    /* END_IMAGE_TX status 0 -> DONE; DONE_RESP 1 -> finished */
    {
        uint32_t end[4] = {4, 16, 25, 0};
        nsent = 0;
        feed_s(&s, end, 4);
        CHECK(nsent == 1 && w(0, 0) == 5 && w(0, 1) == 8 && s.images == 1);
    }
    {
        uint32_t done[3] = {6, 12, 1};
        feed_s(&s, done, 3);
        CHECK(s.finished);
    }
    /* an unknown id: not answered, remembered */
    {
        uint32_t rd[5] = {3, 20, 99, 0, 16};
        nsent = 0;
        feed_s(&s, rd, 5);
        CHECK(nsent == 0 && s.done && s.unknown_id == 99);
    }
    /* nor is image 0, also while no file is open yet */
    {
        uint32_t rd[5] = {3, 20, 0, 0, 16};
        s.done = false;
        s.file_id = 0;
        nsent = 0;
        feed_s(&s, rd, 5);
        CHECK(nsent == 0 && s.done && s.unknown_id == 0);
    }
    /* a crash dump offered: RESET */
    {
        uint32_t md[4] = {9, 16, 0x1000, 0x34};
        nsent = 0;
        feed_s(&s, md, 4);
        CHECK(nsent == 1 && w(0, 0) == 7);
    }
    /* too short: ignored */
    {
        uint32_t rd[3] = {3, 12, 25};
        nsent = 0;
        feed_s(&s, rd, 3);
        CHECK(nsent == 0);
    }
    /* on the phone SBL asks for qdsp6sw.mbn (8) from 52 to its end in one READ_DATA64 (84,111,580 bytes) */
    {
        static uint8_t piece[1 << 20];
        struct mdm_file f;
        uint64_t h = 0xcbf29ce484222325ull, size, at;
        uint32_t rd[8] = {18, 32, 8, 0, 52, 0, 0, 0};
        CHECK(mdm_fat_open(&fat, "image/sdx55m/qdsp6sw.mbn", &f) == 0);
        size = f.size;
        CHECK(size == 84123868);
        for (at = 52; at < size; at += sizeof(piece)) {
            uint32_t take = size - at < sizeof(piece) ? (uint32_t)(size - at) : (uint32_t)sizeof(piece);
            CHECK(mdm_fat_read(&fat, &f, at, piece, take) == 0);
            h = fnv(h, piece, take);
        }
        rd[6] = (uint32_t)(size - 52);
        counting = 1;
        count_bytes = 0;
        count_hash = 0xcbf29ce484222325ull;
        s.done = false;
        feed_s(&s, rd, 8);
        counting = 0;
        CHECK(!s.done && count_bytes == size - 52 && count_hash == h);
        /* past the end by more than 1 MB, or starting past it: refused, nothing sent */
        rd[4] = (uint32_t)(size - 16);
        rd[6] = 16 + (1u << 20) + 1;
        nsent = 0;
        feed_s(&s, rd, 8);
        CHECK(nsent == 0 && s.done);
        s.done = false;
        rd[4] = (uint32_t)(size + 1);
        rd[6] = 16;
        nsent = 0;
        feed_s(&s, rd, 8);
        CHECK(nsent == 0 && s.done);
        s.done = false;
        /* up to 1 MB past the end: zeros */
        rd[4] = (uint32_t)(size - 16);
        rd[6] = 16 + 0x2000;
        nsent = 0;
        feed_s(&s, rd, 8);
        CHECK(nsent == 2 && !s.done && sent[0].n == 0x2000 && sent[1].n == 16 && sent[1].d[0] == 0 &&
              sent[1].d[15] == 0);
    }
    printf("ok sahara\n");

    /* EFS on channel 11, as the modem does it: HELLO, MEM_DEBUG of a 52-byte table, one region of 0x2800 bytes */
    {
        uint32_t hello[12] = {1, 0x30, 2, 1, 0x400, 2}, md[4] = {9, 16, 0x80f63b88, 0x34};
        uint8_t table[52] = {0}, data[0x1000];
        uint32_t base = 0x80200000, len = 0x2800;
        nsent = 0;
        mdm_efs_packet(&s, (uint8_t *)hello, 48);
        CHECK(nsent == 1 && sent[0].ch == 10 && w(0, 0) == 2 && w(0, 5) == 2);
        nsent = 0;
        mdm_efs_packet(&s, (uint8_t *)md, 16);
        CHECK(nsent == 1 && w(0, 0) == 10 && w(0, 1) == 16 && w(0, 2) == 0x80f63b88 && w(0, 3) == 0x34);
        memcpy(table + 4, &base, 4);
        memcpy(table + 8, &len, 4);
        nsent = 0;
        mdm_efs_packet(&s, table, 20);
        mdm_efs_packet(&s, table + 20, 32); /* (the table in two pieces) */
        CHECK(nsent == 1 && w(0, 0) == 10 && w(0, 2) == base && w(0, 3) == 0x1000);
        memset(data, 0x5a, sizeof(data));
        nsent = 0;
        mdm_efs_packet(&s, data, 0x1000);
        CHECK(nsent == 1 && w(0, 2) == base + 0x1000 && w(0, 3) == 0x1000);
        nsent = 0;
        mdm_efs_packet(&s, data, 0x1000);
        CHECK(nsent == 1 && w(0, 2) == base + 0x2000 && w(0, 3) == 0x800);
        nsent = 0;
        mdm_efs_packet(&s, data, 0x800);
        CHECK(nsent == 1 && w(0, 0) == 7 && s.efs.syncs == 1 && s.efs.bytes == 0x2800);
        /* 64-bit: MEM_READ64 is 24 bytes */
        {
            uint32_t md64[6] = {16, 24, 0x1000, 0, 64, 0};
            nsent = 0;
            mdm_efs_packet(&s, (uint8_t *)md64, 24);
            CHECK(nsent == 1 && w(0, 0) == 17 && sent[0].n == 24 && w(0, 2) == 0x1000 && w(0, 4) == 64);
        }
    }
    printf("ok efs\n");

    /* QRTR: HELLO from node 2 (version 2 header) -> our HELLO to it and a lookup from our client port */
    mdm_qrtr_init(&q, &host_platform, mhi, 20);
    {
        uint8_t pk[16 + 20] = {3, 2, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff};
        uint32_t hello[5] = {2, 0, 0, 0, 0};
        memcpy(pk + 16, hello, 20);
        nsent = 0;
        mdm_qrtr_packet(&q, pk, sizeof(pk));
        CHECK(q.node == 2 && q.v2 && q.hellos == 1 && nsent == 2);
        CHECK(sent[0].ch == 20 && sent[0].d[0] == 3 && sent[0].d[1] == 2 && sent[0].d[12] == 2 &&
              sent[0].d[14] == 0xfe);
        CHECK(sent[1].d[1] == 10 && sent[1].d[10] == 0x00 && sent[1].d[11] == 0x40); /* (from port 0x4000) */
    }
    /* NEW_SERVER DMS (2, version 1 instance 0) at node 3 port 0x21, as a lookup's answer to our client port */
    {
        uint8_t pk[16 + 20] = {3, 4, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0x00, 0x40};
        uint32_t serv[5] = {4, 2, 1, 3, 0x21}, node, port;
        memcpy(pk + 16, serv, 20);
        mdm_qrtr_packet(&q, pk, sizeof(pk));
        CHECK(mdm_qrtr_find(&q, 2, &node, &port) && node == 3 && port == 0x21 && q.servers == 1);
        mdm_qrtr_packet(&q, pk, sizeof(pk));
        CHECK(q.servers == 1); /* (once) */
        memset(serv, 0, sizeof(serv));
        serv[0] = 4;
        memcpy(pk + 16, serv, 20);
        mdm_qrtr_packet(&q, pk, sizeof(pk));
        CHECK(q.servers == 1); /* (the empty one that ends an answer) */
    }
    /* QMI: DMS get operating mode, then its response with a matching transaction */
    {
        uint8_t pk[16 + 7 + 7 + 4] = {3, 1, 1, 0, 18, 0, 0, 0, 3, 0, 0x21, 0, 1, 0, 0x00, 0x40};
        uint8_t m[18] = {2, 1, 0, 0x2d, 0, 11, 0, 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 5};
        uint32_t n;
        const uint8_t *v;
        uint16_t err;
        nsent = 0;
        CHECK(mdm_qmi_request(&q, 2, 0x002d, NULL, 0) == 0 && nsent == 1);
        CHECK(sent[0].d[1] == 1 && sent[0].d[12] == 3 && sent[0].d[14] == 0x21 && sent[0].d[16] == 0 &&
              sent[0].d[17] == 1 && sent[0].d[19] == 0x2d);
        CHECK(sent[0].n == 16 + 8); /* (7 bytes padded to 8) */
        memcpy(pk + 16, m, 18);
        nsent = 0;
        mdm_qrtr_packet(&q, pk, 16 + 18);
        CHECK(q.answered && mdm_qmi_result(&q, &err) == 0 && err == 0);
        CHECK((v = mdm_qmi_tlv(&q, 1, &n)) && n == 1 && v[0] == 5);
        /* confirm flag 1: RESUME_TX to node 3 and to the router (node 2) */
        CHECK(nsent == 2 && sent[0].d[1] == 7 && sent[0].d[12] == 3 && sent[1].d[12] == 2);
        /* a stale transaction is not taken */
        CHECK(mdm_qmi_request(&q, 2, 0x002d, NULL, 0) == 0);
        mdm_qrtr_packet(&q, pk, 16 + 18);
        CHECK(!q.answered);
    }
    /* never: the phone number (DMS 0x24); UIM slot status, PIN verify and unblock; NAS scans; voice */
    CHECK(mdm_qmi_request(&q, 2, 0x0024, NULL, 0) == EINVAL);
    CHECK(mdm_qmi_request(&q, 11, 0x0047, NULL, 0) == EINVAL && mdm_qmi_request(&q, 11, 0x0026, NULL, 0) == EINVAL);
    CHECK(mdm_qmi_request(&q, 3, 0x0021, NULL, 0) == EINVAL && mdm_qmi_request(&q, 9, 0x0020, NULL, 0) == EINVAL);
    /* the call test: calls listed, answered, ended and the IMS state are allowed (not announced here);
       dialling (above), the voice service's other requests and IMS settings stay refused */
    CHECK(mdm_qmi_request(&q, 9, 0x002f, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 9, 0x0021, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 9, 0x0022, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 0x21, 0x0020, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 0x21, 0x0021, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 0x21, 0x0033, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 3, 0x004d, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 0x21, 0x0034, NULL, 0) == EINVAL && mdm_qmi_request(&q, 3, 0x004e, NULL, 0) == EINVAL);
    { /* the subscription a client's device numbers are of: 1 or 2, nothing else */
        uint8_t of[8] = {0x01, 4, 0, 1, 0, 0, 0, 0};
        CHECK(mdm_qmi_request(&q, 2, 0x0054, NULL, 0) == EINVAL && mdm_qmi_request(&q, 2, 0x0054, of, 8) == EINVAL &&
              mdm_qmi_request(&q, 2, 0x0054, of, 7) == 0);
        of[3] = 2;
        CHECK(mdm_qmi_request(&q, 2, 0x0054, of, 7) == 0);
        of[3] = 0;
        CHECK(mdm_qmi_request(&q, 2, 0x0054, of, 7) == EINVAL);
        of[3] = 3;
        CHECK(mdm_qmi_request(&q, 2, 0x0054, of, 7) == EINVAL && mdm_qmi_request(&q, 2, 0x0056, NULL, 0) == EINVAL);
    }
    CHECK(mdm_qmi_request(&q, 9, 0x0023, NULL, 0) == EINVAL && mdm_qmi_request(&q, 9, 0x0033, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 0x21, 0x0022, NULL, 0) == EINVAL && mdm_qmi_request(&q, 0x12, 0x0020, NULL, 0) == EINVAL);
    {
        /* the IMS settings may be bound to the primary subscription (or the second) and read; no other, no write */
        static const uint8_t primary[7] = {0x01, 4, 0, 0, 0, 0, 0}, its[7] = {0x01, 4, 0, 1, 0, 0, 0},
                             second[7] = {0x01, 4, 0, 2, 0, 0, 0};
        CHECK(mdm_qmi_request(&q, 0x12, 0x0098, primary, 7) == ENOENT_MDM &&
              mdm_qmi_request(&q, 0x12, 0x0098, its, 7) == ENOENT_MDM &&
              mdm_qmi_request(&q, 0x12, 0x0090, NULL, 0) == ENOENT_MDM);
        CHECK(mdm_qmi_request(&q, 0x12, 0x0098, second, 7) == EINVAL &&
              mdm_qmi_request(&q, 0x12, 0x0098, NULL, 0) == EINVAL &&
              mdm_qmi_request(&q, 0x12, 0x008f, primary, 7) == EINVAL &&
              mdm_qmi_request(&q, 0x12, 0x0090, primary, 7) == EINVAL);
        {
            /* Wi-Fi calling's first step. "Wi-Fi is up": the access point first, then only the address, name
               servers and the name with its length; "gone" and the preference read carry nothing. WDS: told of reverse
               links, on or off; no answer to one, no read of its keys. */
            static const uint8_t up[] = {0x01, 6, 0, 2, 3, 4,    5, 6, 7, 0x10, 4, 0, 9,    9, 9, 9, 0x13, 4,
                                         0,    8, 8, 8, 8, 0x14, 4, 0, 7, 7,    7, 7, 0x1b, 3, 0, 2, 'a',  'b'};
            static const uint8_t no_ap[] = {0x10, 4, 0, 9, 9, 9, 9}, short_ap[] = {0x01, 5, 0, 2, 3, 4, 5, 6};
            static const uint8_t other[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x12, 4, 0, 1, 0, 0, 0};
            static const uint8_t bad_name[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x1b, 3, 0, 5, 'a', 'b'};
            static const uint8_t cut[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x10, 4, 0, 9, 9};
            static const uint8_t on[] = {0x01, 1, 0, 1}, off[] = {0x01, 1, 0, 0}, two[] = {0x01, 1, 0, 2},
                                 done[] = {0x01, 1, 0, 1, 0x02, 4, 0, 1, 0, 0, 0};
            CHECK(mdm_qmi_request(&q, 0x2a, 0x0020, up, sizeof(up)) == ENOENT_MDM &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, up, 9) == ENOENT_MDM &&
                  mdm_qmi_request(&q, 0x2a, 0x0021, NULL, 0) == ENOENT_MDM &&
                  mdm_qmi_request(&q, 0x2a, 0x0023, NULL, 0) == ENOENT_MDM);
            CHECK(mdm_qmi_request(&q, 0x2a, 0x0020, NULL, 0) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, no_ap, sizeof(no_ap)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, short_ap, sizeof(short_ap)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, other, sizeof(other)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, bad_name, sizeof(bad_name)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0020, cut, sizeof(cut)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0021, on, sizeof(on)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x0022, on, sizeof(on)) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x004e, NULL, 0) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x004e, (const uint8_t *)"\1\4\0\3\0\0\0", 7) == EINVAL &&
                  mdm_qmi_request(&q, 0x2a, 0x004e, (const uint8_t *)"\1\4\0\2\0\0\0", 7) == ENOENT_MDM &&
                  mdm_qmi_request(&q, 0x2a, 0x0038, NULL, 0) == EINVAL);
            CHECK(mdm_qmi_request(&q, 1, 0x008d, two, sizeof(two)) == EINVAL &&
                  mdm_qmi_request(&q, 1, 0x008d, NULL, 0) == EINVAL &&
                  mdm_qmi_request(&q, 1, 0x008f, NULL, 0) == EINVAL &&
                  mdm_qmi_request(&q, 1, 0x0090, done, sizeof(done)) == EINVAL);
            CHECK(mdm_qmi_request(&q, 1, 0x008d, on, sizeof(on)) == ENOENT_MDM &&
                  mdm_qmi_request(&q, 1, 0x008d, off, sizeof(off)) == ENOENT_MDM);
            {
                /* "Wi-Fi is up" may also say the three fixed values of a full telling, and no others. The
                   answer to a reverse link and the read of its keys pass only while a program carries the packets. */
                static const uint8_t full[] = {0x01, 6, 0, 2, 3, 4, 5,    6, 7, 0x10, 4, 0, 9, 9,    9, 9, 0x1f,
                                               4,    0, 2, 0, 0, 0, 0x21, 4, 0, 2,    0, 0, 0, 0x24, 1, 0, 1};
                static const uint8_t type1[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x1f, 4, 0, 1, 0, 0, 0};
                static const uint8_t status3[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x21, 4, 0, 3, 0, 0, 0};
                static const uint8_t route0[] = {0x01, 6, 0, 2, 3, 4, 5, 6, 7, 0x24, 1, 0, 0};
                static const uint8_t fails[] = {0x01, 1, 0, 0, 0x02, 4, 0, 9, 0, 0, 0},
                                     odd[] = {0x01, 1, 0, 2, 0x02, 4, 0, 9, 0, 0, 0};
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0020, full, sizeof(full)) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0020, type1, sizeof(type1)) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0020, status3, sizeof(status3)) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0020, route0, sizeof(route0)) == EINVAL);
                q.carry = true;
                CHECK(mdm_qmi_request(&q, 1, 0x0090, done, sizeof(done)) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 1, 0x0090, fails, sizeof(fails)) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 1, 0x008f, NULL, 0) == ENOENT_MDM);
                CHECK(mdm_qmi_request(&q, 1, 0x0090, odd, sizeof(odd)) == EINVAL &&
                      mdm_qmi_request(&q, 1, 0x0090, done, 4) == EINVAL &&
                      mdm_qmi_request(&q, 1, 0x0090, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 1, 0x008f, on, sizeof(on)) == EINVAL);
                q.carry = false;
                CHECK(mdm_qmi_request(&q, 1, 0x0090, done, sizeof(done)) == EINVAL &&
                      mdm_qmi_request(&q, 1, 0x008f, NULL, 0) == EINVAL);
            }
            {
                /* the four further notifications, each only with its one content */
                static const uint8_t change[4] = {0x11, 1, 0, 1}, change_off[4] = {0x11, 1, 0, 0},
                                     limit[4] = {0x10, 1, 0, 1};
                static const uint8_t sw[4] = {0x13, 1, 0, 1}, sw_off[4] = {0x13, 1, 0, 0},
                                     data_off[4] = {0x10, 1, 0, 0}, sw2[4] = {0x13, 1, 0, 2};
                /* (the quality's answer: a profile 1 to 42, met or not, the question's token) */
                static const uint8_t met[25] = {0x01, 4, 0, 42,   0, 0, 0, 0x10, 4, 0, 0,
                                                0,    0, 0, 0x12, 8, 0, 9, 9,    9, 9, 1};
                static const uint8_t other_profile[25] = {0x01, 4, 0, 43, 0, 0, 0, 0x10, 4, 0, 0, 0, 0, 0, 0x12, 8, 0};
                static const uint8_t status5[25] = {0x01, 4, 0, 4, 0, 0, 0, 0x10, 4, 0, 5, 0, 0, 0, 0x12, 8, 0};
                static const uint8_t heard[4] = {0x12, 1, 0, 1}, heard2[4] = {0x12, 1, 0, 2},
                                     unknown[4] = {0x13, 1, 0, 1};
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0038, heard, 4) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, heard2, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, unknown, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0043, met, 14) == EINVAL);
                static const uint8_t able[11] = {0x01, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0},
                                     able3[11] = {0x01, 8, 0, 3, 0, 0, 0, 0, 0, 0, 0};
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0025, change, 4) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0034, sw, 4) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0034, sw_off, 4) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0043, met, 25) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0053, able, 11) == ENOENT_MDM);
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0025, change_off, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0025, limit, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0025, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0034, data_off, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0034, sw2, 4) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0034, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0043, other_profile, 25) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0043, status5, 25) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0043, met, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0053, able3, 11) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0053, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0042, sw, 4) == EINVAL);
            }
            {
                /* what may be tried, and that a tried request passes only while the door is marked */
                static const uint8_t two[8] = {0x12, 1, 0, 1, 0x14, 1, 0, 1}, hw[7] = {0x01, 4, 0, 0, 0, 0, 0};
                CHECK(mdm_try_allowed(0x2a, 0x0038) && mdm_try_allowed(0x49, 0x0020) && mdm_try_allowed(0x24, 0x0022) &&
                      mdm_try_allowed(0x24, 0x0024) && mdm_try_allowed(0x24, 0x0028) &&
                      !mdm_try_allowed(0x24, 0x0023) && !mdm_try_allowed(0x24, 0x0027) &&
                      !mdm_try_allowed(0x24, 0x0026) && !mdm_try_allowed(1, 0x008f) && !mdm_try_allowed(1, 0x0090) &&
                      !mdm_try_allowed(0x12, 0x008f) && !mdm_try_allowed(2, 0x002e) && !mdm_try_allowed(0x0b, 0x0020) &&
                      !mdm_try_allowed(9, 0x0020) && !mdm_try_allowed(5, 0x0020));
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0038, two, 8) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0022, hw, 7) == EINVAL);
                q.door = true;
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0038, two, 8) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x24, 0x0022, hw, 7) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x24, 0x0023, hw, 7) == EINVAL &&
                      mdm_qmi_request(&q, 1, 0x008f, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x12, 0x008f, hw, 7) == EINVAL);
                q.door = false;
            }
            {
                /* "this side picks the systems" on or off, the wishes wanted (two flags, the same), "it carries
                   the packets" 0 or 1; nothing else of those messages, and no pick of a system (0x29) yet */
                static const uint8_t on[7] = {0x10, 4, 0, 1, 0, 0, 0}, two[7] = {0x10, 4, 0, 2, 0, 0, 0},
                                     other[7] = {0x11, 4, 0, 1, 0, 0, 0};
                static const uint8_t wish[8] = {0x1e, 1, 0, 1, 0x1f, 1, 0, 1},
                                     mixed[8] = {0x1e, 1, 0, 1, 0x1f, 1, 0, 0};
                static const uint8_t more[12] = {0x1e, 1, 0, 1, 0x1f, 1, 0, 1, 0x20, 1, 0, 1},
                                     pick[9] = {0x01, 6, 0, 1, 'a', 2, 0, 0, 0};
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0065, on, 7) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, wish, 8) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x49, 0x002b, on, 7) == ENOENT_MDM);
                CHECK(mdm_qmi_request(&q, 0x2a, 0x0065, two, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0065, other, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, mixed, 8) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, more, 12) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0038, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x49, 0x002b, two, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x49, 0x002b, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x49, 0x0020, on, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x49, 0x0028, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x2a, 0x0029, pick, 9) == EINVAL);
            }
            {
                /* the carrier configuration is read only: the selection of type 1 and one's information;
                   no selecting, loading, activating, deleting, deactivating */
                static const uint8_t sel[7] = {0x01, 4, 0, 1, 0, 0, 0}, hw[7] = {0x01, 4, 0, 0, 0, 0, 0};
                static const uint8_t info[] = {0x01, 8, 0, 1, 0, 0, 0, 3, 9, 8, 7, 0x10, 4, 0, 1, 0, 0, 0};
                static const uint8_t no_token[] = {0x01, 8, 0, 1, 0, 0, 0, 3, 9, 8, 7},
                                     wrong_len[] = {0x01, 8, 0, 1, 0, 0, 0, 4, 9, 8, 7, 0x10, 4, 0, 1, 0, 0, 0};
                static const uint8_t set[] = {0x01, 8, 0, 1, 0, 0, 0, 3, 9, 8, 7}, act[7] = {0x01, 4, 0, 1, 0, 0, 0};
                CHECK(mdm_qmi_request(&q, 0x24, 0x0022, sel, 7) == ENOENT_MDM &&
                      mdm_qmi_request(&q, 0x24, 0x0028, info, sizeof(info)) == ENOENT_MDM);
                CHECK(mdm_qmi_request(&q, 0x24, 0x0022, hw, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0022, NULL, 0) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0028, no_token, sizeof(no_token)) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0028, wrong_len, sizeof(wrong_len)) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0023, set, sizeof(set)) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0027, act, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0025, set, sizeof(set)) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0026, set, sizeof(set)) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x002b, act, 7) == EINVAL &&
                      mdm_qmi_request(&q, 0x24, 0x0024, NULL, 0) == EINVAL);
            }
        }
    }
    /* D4: the data session's five WDS requests and WDA's format are allowed (not announced here). D6: also the default
       profile's settings, the session's state and the channel's rates. Other profiles, profile writes, statistics,
       voice and messages stay refused */
    CHECK(mdm_qmi_request(&q, 1, 0x0020, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x0021, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x002d, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x004d, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x00a2, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 0x1a, 0x0020, NULL, 0) == ENOENT_MDM);
    CHECK(mdm_qmi_request(&q, 1, 0x0022, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x0023, NULL, 0) == ENOENT_MDM &&
          mdm_qmi_request(&q, 1, 0x002c, NULL, 0) == ENOENT_MDM);
    CHECK(mdm_qmi_request(&q, 1, 0x002b, NULL, 0) == EINVAL && mdm_qmi_request(&q, 1, 0x0024, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 1, 0x0028, NULL, 0) == EINVAL && mdm_qmi_request(&q, 0x1a, 0x0021, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 1, 0x0027, NULL, 0) == EINVAL && mdm_qmi_request(&q, 1, 0x0029, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 5, 0x0024, NULL, 0) == EINVAL && mdm_qmi_request(&q, 9, 0x0020, NULL, 0) == EINVAL);
    /* (the message service's send, read, acknowledgement and arrival notice are let through, and a dial with
       a number of seven digits or more: tests/test_phone.c) */
    CHECK(mdm_qmi_request(&q, 3, 0x0024, NULL, 0) == ENOENT_MDM); /* (allowed; NAS is not announced in this test) */
    CHECK(mdm_qmi_request(&q, 3, 0x0025, NULL, 0) == ENOENT_MDM); /* D6: the home network */
    /* D3: the provisioning request is allowed (UIM is not announced yet). D6: of the card's files only the card's
       number (2FE2) and the subscriber's (6F07) may be read; no other file, no record, no write, no PIN request, no
       slot switch */
    CHECK(mdm_qmi_request(&q, 11, 0x0038, NULL, 0) == ENOENT_MDM);
    {
        uint8_t f[20] = {0x01, 2, 0, 6, 0, 0x02, 5, 0, 0xe2, 0x2f, 2, 0x00, 0x3f, 0x03, 4, 0, 0, 0, 0, 0};
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == ENOENT_MDM);
        f[8] = 0x07;
        f[9] = 0x6f;
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == ENOENT_MDM);
        f[8] = 0x40; /* 6F40: the phone number */
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == EINVAL);
        f[8] = 0xe2; /* 6FE2 */
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == EINVAL);
        f[9] = 0x2f;
        f[5] = 0x04; /* 2FE2, but not said as the file */
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == EINVAL);
        f[5] = 0x02;
        f[6] = 1; /* a file TLV of one byte */
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 20) == EINVAL);
        f[6] = 5;
        CHECK(mdm_qmi_request(&q, 11, 0x0020, f, 12) == EINVAL &&
              mdm_qmi_request(&q, 11, 0x0020, f, 5) == EINVAL);  /* (cut) */
        CHECK(mdm_qmi_request(&q, 11, 0x0021, f, 20) == EINVAL); /* (a record of that file) */
    }
    CHECK(mdm_qmi_request(&q, 11, 0x0020, NULL, 0) == EINVAL && mdm_qmi_request(&q, 11, 0x0021, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 11, 0x0022, NULL, 0) == EINVAL && mdm_qmi_request(&q, 11, 0x0023, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 11, 0x0025, NULL, 0) == EINVAL && mdm_qmi_request(&q, 11, 0x0027, NULL, 0) == EINVAL &&
          mdm_qmi_request(&q, 11, 0x0028, NULL, 0) == EINVAL && mdm_qmi_request(&q, 11, 0x0046, NULL, 0) == EINVAL);
    /* D6: DMS Get IDs (the device's number, for Windows) goes out; a request longer than the buffer does not */
    {
        static uint8_t big[321];
        nsent = 0;
        CHECK(mdm_qmi_request(&q, 2, 0x0025, NULL, 0) == 0 && nsent == 1 && sent[0].d[19] == 0x25);
        CHECK(mdm_qmi_request(&q, 2, 0x002e, big, 321) == EMSGSIZE && nsent == 1);
        CHECK(mdm_qmi_request(&q, 2, 0x002e, big, 320) == 0 && nsent == 2 && sent[1].n == 16 + 328);
        mdm_qmi_forget(&q);
        CHECK(q.reply_length == 0);
    }
    /* version 1 header: 32 bytes, our replies follow the modem's version only for its first datagram */
    {
        uint32_t h[8] = {1, 4, 3, 0x22, 0, 20, 1, 0xfffffffe}, serv[5] = {4, 11, 1, 3, 0x22};
        uint8_t pk[52];
        memcpy(pk, h, 32);
        memcpy(pk + 32, serv, 20);
        mdm_qrtr_packet(&q, pk, 52);
        CHECK(q.servers == 2);
        mdm_qrtr_packet(&q, pk, 40);
        CHECK(q.servers == 2 && q.dropped == 1); /* (truncated) */
        h[5] = 0xfffffff0;
        memcpy(pk, h, 32);
        mdm_qrtr_packet(&q, pk, 52);
        CHECK(q.dropped == 2); /* (size overflow) */
    }
    /* the modem looks for a service of ours: the empty NEW_SERVER */
    {
        uint8_t pk[16 + 20] = {3, 10, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff};
        uint32_t look[5] = {10, 4096, 0, 0, 0};
        memcpy(pk + 16, look, 20);
        nsent = 0;
        mdm_qrtr_packet(&q, pk, sizeof(pk));
        CHECK(nsent == 1 && sent[0].d[1] == 4 && q.lookups_from_modem == 1);
        CHECK(w(0, 4) == 4 && w(0, 5) == 0 && w(0, 7) == 0);
    }
    printf("ok qrtr\n");

    /* D2: the TFTP server */
    {
        static struct mdm_qrtr q2;
        static struct mdm_tftp t;
        static uint8_t file[0x4000], got[0x4000];
        struct mdm_file mf;
        uint32_t n, size;
        const uint8_t *d;
        const char *rdo[] = {"blksize", "7680", "timeoutms", "1000", "tsize", "0", "wsize", "10", NULL};
        const char *part[] = {"blksize", "7680", "timeoutms", "1000", "seek", "4096",
                              "wsize",   "10",   "rsize",     "8192", NULL};
        const char *wro[] = {"blksize", "7680", "timeoutms", "1000", "wsize", "10", NULL};
        static const char so[] = "/readonly/firmware/image/modem_pr/so/510_0_0.mbn";

        CHECK(mdm_fat_open(&fat, "image/modem_pr/so/510_0_0.mbn", &mf) == 0 && mf.size > 4096 + 8192);
        size = mf.size;
        CHECK(mdm_fat_read(&fat, &mf, 0, file, sizeof(file)) == 0);
        mdm_qrtr_init(&q2, &host_platform, mhi, 20);
        mdm_tftp_init(&t, &host_platform, &fat, &q2);
        q2.tftp = &t;
        /* the modem's first datagram (its HELLO): announced once at first contact, once at HELLO */
        {
            uint8_t pk[16 + 20] = {3, 2, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff};
            uint32_t hello[5] = {2, 0, 0, 0, 0};
            memcpy(pk + 16, hello, 20);
            nsent = 0;
            mdm_qrtr_packet(&q2, pk, sizeof(pk));
            CHECK(nsent == 24 && q2.tftp_announced == 2);
            CHECK(sent[0].d[1] == 4 && w(0, 4) == 4 && w(0, 5) == 4096 && w(0, 6) == 1 && w(0, 7) == 1 &&
                  w(0, 8) == 0x4002);
            CHECK(w(4, 6) == (1u | 4u << 8) && w(5, 6) == 0 && w(10, 6) == 5);
        }
        /* its lookup of 4096: announced, then the empty NEW_SERVER */
        {
            uint8_t pk[16 + 20] = {3, 10, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff};
            uint32_t look[5] = {10, 4096, 0, 0, 0};
            memcpy(pk + 16, look, 20);
            nsent = 0;
            mdm_qrtr_packet(&q2, pk, sizeof(pk));
            CHECK(nsent == 12 && w(11, 4) == 4 && w(11, 5) == 0);
        }
        /* a size-only read (as logged): OACK blksize 1024, wsize 1, tsize; then the client's error 9 ends it */
        nsent = 0;
        tftp_req(&q2, 39, 1, so, rdo);
        CHECK(nsent == 1 && oack_has(0, "blksize", 1024) && oack_has(0, "wsize", 1) && oack_has(0, "tsize", size));
        CHECK(sent[0].d[12] == 3 && sent[0].d[14] == 39 && sent[0].d[10] == 0x02 && sent[0].d[11] == 0x40);
        tftp_op(&q2, 39, 5, 9, (const uint8_t *)"End of Transfer", 16);
        CHECK(t.client_errors == 0 && !t.s[0].used);
        /* seek 4096, rsize 8192: ACK 0 -> DATA 1 ... DATA 8 (1024 each), DATA 9 empty, its ACK ends it */
        nsent = 0;
        tftp_req(&q2, 42, 1, so, part);
        CHECK(nsent == 1 && oack_has(0, "blksize", 1024));
        for (uint32_t b = 0; b <= 8; b++) {
            nsent = 0;
            tftp_op(&q2, 42, 4, b, NULL, 0);
            d = pay(0, &n);
            CHECK(nsent == 1 && d[1] == 3 && (uint32_t)(d[2] << 8 | d[3]) == b + 1);
            CHECK(n == 4 + (b < 8 ? 1024u : 0u));
            if (b < 8)
                memcpy(got + b * 1024, d + 4, 1024);
        }
        CHECK(!memcmp(got, file + 4096, 8192));
        nsent = 0;
        tftp_op(&q2, 42, 4, 8, NULL, 0); /* the client had not had DATA 9: again */
        CHECK(nsent == 1 && t.resent == 1);
        nsent = 0;
        tftp_op(&q2, 42, 4, 9, NULL, 0);
        CHECK(nsent == 0 && t.done == 1);
        nsent = 0;
        tftp_op(&q2, 42, 4, 9, NULL, 0); /* (over: unknown transfer) */
        CHECK(nsent == 1 && pay(0, &n)[1] == 5 && pay(0, &n)[3] == 5);
        /* no options: DATA 1 at once, 512 bytes */
        nsent = 0;
        tftp_req(&q2, 50, 1, "/readonly/image/modem_pr/so/510_0_0.mbn", NULL);
        d = pay(0, &n);
        CHECK(nsent == 1 && d[1] == 3 && d[3] == 1 && n == 4 + 512 && !memcmp(d + 4, file, 512));
        /* missing files: error 1; a write outside /readwrite: error 2 */
        nsent = 0;
        tftp_req(&q2, 51, 1, "/readonly/firmware/image/modem_pr/no_such.mbn", rdo);
        CHECK(nsent == 1 && pay(0, &n)[1] == 5 && pay(0, &n)[3] == 1 && t.missing == 1);
        nsent = 0;
        tftp_req(&q2, 52, 1, "/readwrite/mcfg.tmp", rdo);
        CHECK(nsent == 1 && pay(0, &n)[3] == 1 && t.missing == 2);
        nsent = 0;
        tftp_req(&q2, 53, 2, "/readonly/firmware/image/x", wro);
        CHECK(nsent == 1 && pay(0, &n)[1] == 5 && pay(0, &n)[3] == 2 && t.refused == 1);
        /* mcfg.tmp as logged: written (1 byte), then read back */
        nsent = 0;
        tftp_req(&q2, 93, 2, "/readwrite/mcfg.tmp", wro);
        CHECK(nsent == 1 && oack_has(0, "blksize", 1024) && oack_has(0, "wsize", 1));
        nsent = 0;
        tftp_op(&q2, 93, 3, 1, (const uint8_t *)"\x01", 1);
        CHECK(nsent == 1 && pay(0, &n)[1] == 4 && pay(0, &n)[3] == 1 && t.bytes_in == 1 && t.store[0].size == 1);
        nsent = 0;
        tftp_req(&q2, 94, 1, "/readwrite/mcfg.tmp", rdo);
        CHECK(nsent == 1 && oack_has(0, "tsize", 1));
        nsent = 0;
        tftp_op(&q2, 94, 4, 0, NULL, 0);
        d = pay(0, &n);
        CHECK(nsent == 1 && n == 5 && d[4] == 1);
        /* the limit: 64 full blocks fit, the 65th is refused and the file dropped */
        {
            static uint8_t block[1024];
            memset(block, 0x5a, sizeof(block));
            nsent = 0;
            tftp_req(&q2, 95, 2, "/readwrite/big", wro);
            for (uint32_t b = 1; b <= 64; b++) {
                nsent = 0;
                tftp_op(&q2, 95, 3, b, block, 1024);
                CHECK(nsent == 1 && pay(0, &n)[1] == 4);
            }
            nsent = 0;
            tftp_op(&q2, 95, 3, 64, block, 1024); /* a repeat: acknowledged again, not appended */
            CHECK(nsent == 1 && pay(0, &n)[1] == 4 && t.store[1].size == 0x10000);
            nsent = 0;
            tftp_op(&q2, 95, 3, 65, block, 1024);
            CHECK(nsent == 1 && pay(0, &n)[1] == 5 && pay(0, &n)[3] == 3 && !t.store[1].used);
        }
        /* a malformed request: no zero after the name */
        {
            uint8_t bad[6] = {0, 1, 'a', 'b', 'c', 'd'};
            nsent = 0;
            tftp_in(&q2, 96, bad, 6);
            CHECK(nsent == 1 && pay(0, &n)[3] == 4);
        }
        mdm_tftp_free(&t);
        printf("ok tftp\n");
    }
    mdm_fat_unmount(&fat);
    printf("PASS test_proto\n");
    return 0;
}
