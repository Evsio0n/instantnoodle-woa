/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/registry_keys.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* ODM comparison tables for hk_registry_read.c only. */
static const struct sr_key sr_keys_0[] = {
    {"bus_type",SR_I64, INT64_C(0), 0,0},
    {"bus_instance",SR_I64, INT64_C(5), 0,0},
    {"slave_config",SR_I64, INT64_C(70), 0,0},
    {"min_bus_speed_khz",SR_I64, INT64_C(400), 0,0},
    {"max_bus_speed_khz",SR_I64, INT64_C(400), 0,0},
    {"reg_addr_type",SR_I64, INT64_C(0), 0,0},
    {"dri_irq_num",SR_I64, INT64_C(136), 0,0},
    {"irq_pull_type",SR_I64, INT64_C(2), 0,1},
    {"irq_is_chip_pin",SR_I64, INT64_C(1), 0,0},
    {"irq_drive_strength",SR_I64, INT64_C(0), 0,1},
    {"irq_trigger_type",SR_I64, INT64_C(1), 0,0},
    {"num_rail",SR_I64, INT64_C(2), 0,0},
    {"rail_on_state",SR_I64, INT64_C(2), 0,1},
    {"vdd_rail",SR_STRING, 0, "/pmic/client/sensor_vdd",0},
    {"vddio_rail",SR_STRING, 0, "/pmic/client/sensor_vddio",0},
    {"rigid_body_type",SR_I64, INT64_C(0), 0,0},
};
static const struct sr_key sr_keys_1[] = {
    {"is_dri",SR_I64, INT64_C(1), 0,0},
    {"hw_id",SR_I64, INT64_C(0), 0,0},
    {"res_idx",SR_I64, INT64_C(0), 0,0},
    {"sync_stream",SR_I64, INT64_C(0), 0,0},
};
static const struct sr_key sr_keys_2[] = {
    {"bus_type",SR_I64, INT64_C(0), 0,0},
    {"bus_instance",SR_I64, INT64_C(5), 0,0},
    {"slave_config",SR_I64, INT64_C(57), 0,0},
    {"min_bus_speed_khz",SR_I64, INT64_C(400), 0,0},
    {"max_bus_speed_khz",SR_I64, INT64_C(400), 0,0},
    {"reg_addr_type",SR_I64, INT64_C(0), 0,0},
    {"dri_irq_num",SR_I64, INT64_C(122), 0,0},
    {"irq_pull_type",SR_I64, INT64_C(2), 0,0},
    {"irq_is_chip_pin",SR_I64, INT64_C(1), 0,0},
    {"irq_drive_strength",SR_I64, INT64_C(0), 0,0},
    {"irq_trigger_type",SR_I64, INT64_C(1), 0,0},
    {"num_rail",SR_I64, INT64_C(2), 0,0},
    {"rail_on_state",SR_I64, INT64_C(2), 0,0},
    {"vdd_rail",SR_STRING, 0, "/pmic/client/sensor_vdd",0},
    {"vddio_rail",SR_STRING, 0, "/pmic/client/sensor_vddio",0},
    {"rigid_body_type",SR_I64, INT64_C(0), 0,0},
};
static const struct sr_key sr_keys_3[] = {
    {"is_dri",SR_I64, INT64_C(0), 0,0},
    {"hw_id",SR_I64, INT64_C(0), 0,0},
    {"res_idx",SR_I64, INT64_C(0), 0,0},
    {"sync_stream",SR_I64, INT64_C(0), 0,0},
};
static const struct sr_group sr_groups[] = {
    {"alsps_platform.config",sr_keys_0,sizeof(sr_keys_0)/sizeof(sr_keys_0[0])},
    {"alsps.als.config",sr_keys_1,sizeof(sr_keys_1)/sizeof(sr_keys_1[0])},
    {"cct_platform.config",sr_keys_2,sizeof(sr_keys_2)/sizeof(sr_keys_2[0])},
    {"cct_commom.als.config",sr_keys_3,sizeof(sr_keys_3)/sizeof(sr_keys_3[0])},
};
