/* SPDX-License-Identifier: MIT */
/* core/fat.c against a copy of the phone's modem_a: every file of image/sdx55m read
 * whole and in odd pieces, compared with files mtools extracted (argv[2]). */
#include "host.h"
#include "core/fat.h"

static const char *names[] = {
    "sbl1.mbn",        "tz.mbn",      "aop.mbn",    "qdsp6sw.mbn", "mdmddr.mbn", "multi_image_qti.mbn",
    "multi_image.mbn", "xbl_cfg.elf", "devcfg.mbn", "hyp.mbn",     "apdp.mbn",   "sec.elf",
    "acdb.mbn",        "apps.mbn",    "efs1.bin",   "modemr.jsn"};

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(*n ? *n : 1);
    if (fread(b, 1, *n, f) != *n) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    struct mdm_fat fat;
    CHECK(argc == 3 && host_open_part(MDM_PART_MODEM, argv[1]) == 0);
    CHECK(mdm_fat_mount(&fat, &host_platform, MDM_PART_MODEM) == 0);
    host_quiet = 1;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[256], ref[512];
        struct mdm_file file;
        size_t n;
        uint8_t *want, *got;
        snprintf(path, sizeof(path), "image/sdx55m/%s", names[i]);
        snprintf(ref, sizeof(ref), "%s/%s", argv[2], names[i]);
        want = slurp(ref, &n);
        CHECK(want != NULL);
        CHECK(mdm_fat_open(&fat, path, &file) == 0);
        CHECK(file.size == n);
        got = malloc(n + 1);
        CHECK(mdm_fat_read(&fat, &file, 0, got, (uint32_t)n) == 0 && memcmp(got, want, n) == 0);
        /* forward pieces of 0x2000 bytes from odd places (the Sahara pattern), then backwards */
        memset(got, 0, n);
        for (uint64_t at = 0; at < n; at += 0x2000 - 17) {
            uint32_t take = n - at < 0x2000 ? (uint32_t)(n - at) : 0x2000;
            CHECK(mdm_fat_read(&fat, &file, at, got + at, take) == 0);
        }
        CHECK(memcmp(got, want, n) == 0);
        for (uint64_t at = n; at > 0;) {
            uint32_t take = at < 0x1003 ? (uint32_t)at : 0x1003;
            at -= take;
            CHECK(mdm_fat_read(&fat, &file, at, got + at, take) == 0 && memcmp(got + at, want + at, take) == 0);
        }
        CHECK(mdm_fat_read(&fat, &file, n, got, 1) == EINVAL);
        printf("ok %-20s %10zu bytes\n", names[i], n);
        free(got);
        free(want);
    }
    {
        struct mdm_file file;
        CHECK(mdm_fat_open(&fat, "image/sdx55m/none.mbn", &file) == ENOENT_MDM);
        CHECK(mdm_fat_open(&fat, "IMAGE/SDX55M/SBL1.MBN", &file) == 0);
        CHECK(mdm_fat_open(&fat, "image/sdx55m", &file) == EINVAL);
    }
    mdm_fat_unmount(&fat);
    printf("PASS test_fat\n");
    return 0;
}
