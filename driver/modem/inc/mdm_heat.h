/* SPDX-License-Identifier: MIT */
/* mdm_heat.h -- the modem's own temperature sensors, read only.  *
 * Qualcomm's thermal sensor service (QMI service 0x17) as the public Linux kernel describes it
 * (drivers/thermal/qcom/thermal_sensor_service_v01.c, qmi_sensors.c): the list of sensors (0x20), and one report of a
 * sensor's temperature now (0x21 with "send the current one" and no thresholds; the report comes as indication 0x22).
 * Nothing is set in the modem: no threshold, no limit. */
#ifndef MDM_HEAT_H
#define MDM_HEAT_H

#include <stdbool.h>
#include <stdint.h>

#define MDM_HEAT_SERVICE 0x17u
#define MDM_HEAT_SENSORS 16u /* the most kept; the rest are counted */
#define MDM_HEAT_NAME    24u
#define MDM_HEAT_ASK     48u /* room for a request */
#define MDM_HEAT_NONE    (-1000)

struct mdm_heat {
    uint32_t sensors; /* kept */
    uint32_t more;    /* the modem has these too */
    uint32_t reports;

    struct mdm_heat_sensor {
        char name[MDM_HEAT_NAME];
        int32_t c; /* whole degrees Celsius, MDM_HEAT_NONE: not read */
    } sensor[MDM_HEAT_SENSORS];
};

/* the answer to the list's request (its TLVs) */
void mdm_heat_list(struct mdm_heat *h, const uint8_t *b, uint32_t n);
/* the request for one report of a sensor: its length, 0 when the name is none */
uint32_t mdm_heat_ask(uint8_t *t, const char *name);
/* a report: the sensor's number, or -1 when it is none of the list or says no temperature */
int mdm_heat_report(struct mdm_heat *h, const uint8_t *b, uint32_t n);
/* the requests this side may send */
bool mdm_heat_allowed(uint16_t message, const uint8_t *t, uint32_t n);

#endif
