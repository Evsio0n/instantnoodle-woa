/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_oem130_words.h.
 * Modified 2026-12-02 to 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Data table for slpi_oem130.c only. Offsets follow the OP8 13.1 parser and IN2010 DTB.
 * /soc/oplus_sensor/gsensor@0 uses name 8 (BMI260), registry bus and IRQ, direction 1. */
static const struct so130_word so130_oem_words[]={
    {8u,0xff01ff08u},
    /* type2 magnetometer: msensor@0 (name 1) and msensor@1 (name 2) */
    {1116u,0x00000002u},
    {1120u,0xff04ff01u},
    {1164u,0x00002710u},
    {1196u,0x00002710u},
    {1228u,0x00002710u},
    {1304u,0xff04ff02u},
    {1348u,0x00002705u},
    {1356u,0x000001b3u},
    {1364u,0x00000036u},
    {1372u,0x000000a0u},
    {1380u,0x0000275fu},
    {1388u,0x00000041u},
    {1392u,0x00000001u},
    {1396u,0x0000007du},
    {1404u,0x0000005du},
    {1408u,0x00000001u},
    {1412u,0x0000282cu},
    {1672u,0x00000003u},
    {1676u,0x88ff0501u},
    {1744u,0x000003e9u},
    {1820u,0x00000002u},
    {1824u,0x00000001u},
    {1832u,0x000001d2u},
    {1840u,0x0000000au},
    {1844u,0x00000421u},
    {2228u,0x00000004u},
    {2232u,0x88ff0501u},
    {2236u,0x00000004u},
    {2240u,0x00000001u},
    {2244u,0x00000023u},
    {2248u,0x00000003u},
    {2252u,0x00000080u},
    {2376u,0x00000001u},
    {2380u,0x00000a28u},
};
