// SPDX-License-Identifier: MIT
/* HID sensor collection for VHF. IDs 1..4 describe acceleration, illuminance,
   angular velocity and proximity. The light feature includes AutoBrightnessPreferred
   (0x04E2). Report packing and sample conversion live in op8sens.c.
   Layout reference: Microsoft's "HID Sensors Usages" white paper. */
#include <ntddk.h>
#include "descriptor.h"

const UCHAR Desc[] = {
    0x05, 0x20,                   /* Usage Page Sensor */
    0x09, 0x01,                   /* Usage Sensor collection */
    0xA1, 0x01,                   /* Collection Application */
    0x85, 0x01,                   /* Report ID 1 */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x09, 0x73,                   /* Usage Motion: Accelerometer 3D */
    0xA1, 0x00,                   /* Collection Physical */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x09, 0x03,             /* Usage Property: Connection type */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x02,                   /* Logical Maximum 2 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x30, 0x08,             /* Usage Selector 0x0830 */
    0x0A, 0x31, 0x08,             /* Usage Selector 0x0831 */
    0x0A, 0x32, 0x08,             /* Usage Selector 0x0832 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x16, 0x03,             /* Usage Property: Reporting state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x40, 0x08,             /* Usage Selector 0x0840 */
    0x0A, 0x41, 0x08,             /* Usage Selector 0x0841 */
    0x0A, 0x42, 0x08,             /* Usage Selector 0x0842 */
    0x0A, 0x43, 0x08,             /* Usage Selector 0x0843 */
    0x0A, 0x44, 0x08,             /* Usage Selector 0x0844 */
    0x0A, 0x45, 0x08,             /* Usage Selector 0x0845 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x19, 0x03,             /* Usage Property: Power state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x50, 0x08,             /* Usage Selector 0x0850 */
    0x0A, 0x51, 0x08,             /* Usage Selector 0x0851 */
    0x0A, 0x52, 0x08,             /* Usage Selector 0x0852 */
    0x0A, 0x53, 0x08,             /* Usage Selector 0x0853 */
    0x0A, 0x54, 0x08,             /* Usage Selector 0x0854 */
    0x0A, 0x55, 0x08,             /* Usage Selector 0x0855 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x0E, 0x03,             /* Usage Property: Report interval */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x27, 0xFF, 0xFF, 0xFF, 0xFF, /* Logical Maximum 4294967295 */
    0x75, 0x20,                   /* Report Size 32 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x00,                   /* Unit Exponent 0 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x52, 0x14,             /* Usage Change sensitivity (absolute) of Acceleration */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x52, 0x24,             /* Usage Maximum of Acceleration */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x52, 0x34,             /* Usage Minimum of Acceleration */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x02, 0x02,             /* Usage Event: Sensor event */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x10, 0x08,             /* Usage Selector 0x0810 */
    0x0A, 0x11, 0x08,             /* Usage Selector 0x0811 */
    0x0A, 0x12, 0x08,             /* Usage Selector 0x0812 */
    0x0A, 0x13, 0x08,             /* Usage Selector 0x0813 */
    0x0A, 0x14, 0x08,             /* Usage Selector 0x0814 */
    0x0A, 0x15, 0x08,             /* Usage Selector 0x0815 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x53, 0x04,             /* Usage Data: Acceleration X */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0x54, 0x04,             /* Usage Data: Acceleration Y */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0x55, 0x04,             /* Usage Data: Acceleration Z */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0x51, 0x04,             /* Usage Data: Motion state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x01,                   /* Logical Maximum 1 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0xC0,                         /* End Collection */
    0x85, 0x02,                   /* Report ID 2 */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x09, 0x41,                   /* Usage Light: Ambient light */
    0xA1, 0x00,                   /* Collection Physical */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x09, 0x03,             /* Usage Property: Connection type */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x02,                   /* Logical Maximum 2 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x30, 0x08,             /* Usage Selector 0x0830 */
    0x0A, 0x31, 0x08,             /* Usage Selector 0x0831 */
    0x0A, 0x32, 0x08,             /* Usage Selector 0x0832 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x16, 0x03,             /* Usage Property: Reporting state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x40, 0x08,             /* Usage Selector 0x0840 */
    0x0A, 0x41, 0x08,             /* Usage Selector 0x0841 */
    0x0A, 0x42, 0x08,             /* Usage Selector 0x0842 */
    0x0A, 0x43, 0x08,             /* Usage Selector 0x0843 */
    0x0A, 0x44, 0x08,             /* Usage Selector 0x0844 */
    0x0A, 0x45, 0x08,             /* Usage Selector 0x0845 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x19, 0x03,             /* Usage Property: Power state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x50, 0x08,             /* Usage Selector 0x0850 */
    0x0A, 0x51, 0x08,             /* Usage Selector 0x0851 */
    0x0A, 0x52, 0x08,             /* Usage Selector 0x0852 */
    0x0A, 0x53, 0x08,             /* Usage Selector 0x0853 */
    0x0A, 0x54, 0x08,             /* Usage Selector 0x0854 */
    0x0A, 0x55, 0x08,             /* Usage Selector 0x0855 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x0E, 0x03,             /* Usage Property: Report interval */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x27, 0xFF, 0xFF, 0xFF, 0xFF, /* Logical Maximum 4294967295 */
    0x75, 0x20,                   /* Report Size 32 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x00,                   /* Unit Exponent 0 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xD1, 0xE4,             /* Usage Change sensitivity (relative) of Illuminance */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0x10, 0x27,             /* Logical Maximum 10000 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xD1, 0x24,             /* Usage Maximum of Illuminance */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0F,                   /* Unit Exponent -1 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xD1, 0x34,             /* Usage Minimum of Illuminance */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0F,                   /* Unit Exponent -1 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xE2, 0x04,             /* Usage Property: Auto-brightness preferred */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x01,                   /* Logical Maximum 1 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x00,                   /* Unit Exponent 0 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x02, 0x02,             /* Usage Event: Sensor event */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x10, 0x08,             /* Usage Selector 0x0810 */
    0x0A, 0x11, 0x08,             /* Usage Selector 0x0811 */
    0x0A, 0x12, 0x08,             /* Usage Selector 0x0812 */
    0x0A, 0x13, 0x08,             /* Usage Selector 0x0813 */
    0x0A, 0x14, 0x08,             /* Usage Selector 0x0814 */
    0x0A, 0x15, 0x08,             /* Usage Selector 0x0815 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0xD1, 0x04,             /* Usage Data: Illuminance */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x55, 0x0F,                   /* Unit Exponent -1 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0xC0,                         /* End Collection */
    0x85, 0x03,                   /* Report ID 3 */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x09, 0x76,                   /* Usage Motion: Gyrometer 3D */
    0xA1, 0x00,                   /* Collection Physical */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x09, 0x03,             /* Usage Property: Connection type */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x02,                   /* Logical Maximum 2 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x30, 0x08,             /* Usage Selector 0x0830 */
    0x0A, 0x31, 0x08,             /* Usage Selector 0x0831 */
    0x0A, 0x32, 0x08,             /* Usage Selector 0x0832 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x16, 0x03,             /* Usage Property: Reporting state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x40, 0x08,             /* Usage Selector 0x0840 */
    0x0A, 0x41, 0x08,             /* Usage Selector 0x0841 */
    0x0A, 0x42, 0x08,             /* Usage Selector 0x0842 */
    0x0A, 0x43, 0x08,             /* Usage Selector 0x0843 */
    0x0A, 0x44, 0x08,             /* Usage Selector 0x0844 */
    0x0A, 0x45, 0x08,             /* Usage Selector 0x0845 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x19, 0x03,             /* Usage Property: Power state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x50, 0x08,             /* Usage Selector 0x0850 */
    0x0A, 0x51, 0x08,             /* Usage Selector 0x0851 */
    0x0A, 0x52, 0x08,             /* Usage Selector 0x0852 */
    0x0A, 0x53, 0x08,             /* Usage Selector 0x0853 */
    0x0A, 0x54, 0x08,             /* Usage Selector 0x0854 */
    0x0A, 0x55, 0x08,             /* Usage Selector 0x0855 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x0E, 0x03,             /* Usage Property: Report interval */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x27, 0xFF, 0xFF, 0xFF, 0xFF, /* Logical Maximum 4294967295 */
    0x75, 0x20,                   /* Report Size 32 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x00,                   /* Unit Exponent 0 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x56, 0x14,             /* Usage Change sensitivity (absolute) of Angular velocity */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x56, 0x24,             /* Usage Maximum of Angular velocity */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0x56, 0x34,             /* Usage Minimum of Angular velocity */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x02, 0x02,             /* Usage Event: Sensor event */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x10, 0x08,             /* Usage Selector 0x0810 */
    0x0A, 0x11, 0x08,             /* Usage Selector 0x0811 */
    0x0A, 0x12, 0x08,             /* Usage Selector 0x0812 */
    0x0A, 0x13, 0x08,             /* Usage Selector 0x0813 */
    0x0A, 0x14, 0x08,             /* Usage Selector 0x0814 */
    0x0A, 0x15, 0x08,             /* Usage Selector 0x0815 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x57, 0x04,             /* Usage Data: Angular velocity X */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0x58, 0x04,             /* Usage Data: Angular velocity Y */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0x59, 0x04,             /* Usage Data: Angular velocity Z */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0E,                   /* Unit Exponent -2 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0xC0,                         /* End Collection */
    0x85, 0x04,                   /* Report ID 4 */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x09, 0x12,                   /* Usage Biometric: Human proximity */
    0xA1, 0x00,                   /* Collection Physical */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x09, 0x03,             /* Usage Property: Connection type */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x02,                   /* Logical Maximum 2 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x30, 0x08,             /* Usage Selector 0x0830 */
    0x0A, 0x31, 0x08,             /* Usage Selector 0x0831 */
    0x0A, 0x32, 0x08,             /* Usage Selector 0x0832 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x16, 0x03,             /* Usage Property: Reporting state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x40, 0x08,             /* Usage Selector 0x0840 */
    0x0A, 0x41, 0x08,             /* Usage Selector 0x0841 */
    0x0A, 0x42, 0x08,             /* Usage Selector 0x0842 */
    0x0A, 0x43, 0x08,             /* Usage Selector 0x0843 */
    0x0A, 0x44, 0x08,             /* Usage Selector 0x0844 */
    0x0A, 0x45, 0x08,             /* Usage Selector 0x0845 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x19, 0x03,             /* Usage Property: Power state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x50, 0x08,             /* Usage Selector 0x0850 */
    0x0A, 0x51, 0x08,             /* Usage Selector 0x0851 */
    0x0A, 0x52, 0x08,             /* Usage Selector 0x0852 */
    0x0A, 0x53, 0x08,             /* Usage Selector 0x0853 */
    0x0A, 0x54, 0x08,             /* Usage Selector 0x0854 */
    0x0A, 0x55, 0x08,             /* Usage Selector 0x0855 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0xB1, 0x00,                   /* Feature Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x0E, 0x03,             /* Usage Property: Report interval */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x27, 0xFF, 0xFF, 0xFF, 0xFF, /* Logical Maximum 4294967295 */
    0x75, 0x20,                   /* Report Size 32 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x00,                   /* Unit Exponent 0 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xB2, 0x14,             /* Usage Change sensitivity (absolute) of Proximity range */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x26, 0xFF, 0xFF,             /* Logical Maximum 65535 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0D,                   /* Unit Exponent -3 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xB2, 0x24,             /* Usage Maximum of Proximity range */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0D,                   /* Unit Exponent -3 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x0A, 0xB2, 0x34,             /* Usage Minimum of Proximity range */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0D,                   /* Unit Exponent -3 */
    0xB1, 0x02,                   /* Feature Data, Variable, Absolute */
    0x05, 0x20,                   /* Usage Page Sensor */
    0x0A, 0x01, 0x02,             /* Usage Event: Sensor state */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x06,                   /* Logical Maximum 6 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x00, 0x08,             /* Usage Selector 0x0800 */
    0x0A, 0x01, 0x08,             /* Usage Selector 0x0801 */
    0x0A, 0x02, 0x08,             /* Usage Selector 0x0802 */
    0x0A, 0x03, 0x08,             /* Usage Selector 0x0803 */
    0x0A, 0x04, 0x08,             /* Usage Selector 0x0804 */
    0x0A, 0x05, 0x08,             /* Usage Selector 0x0805 */
    0x0A, 0x06, 0x08,             /* Usage Selector 0x0806 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0x02, 0x02,             /* Usage Event: Sensor event */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x05,                   /* Logical Maximum 5 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0xA1, 0x02,                   /* Collection Logical */
    0x0A, 0x10, 0x08,             /* Usage Selector 0x0810 */
    0x0A, 0x11, 0x08,             /* Usage Selector 0x0811 */
    0x0A, 0x12, 0x08,             /* Usage Selector 0x0812 */
    0x0A, 0x13, 0x08,             /* Usage Selector 0x0813 */
    0x0A, 0x14, 0x08,             /* Usage Selector 0x0814 */
    0x0A, 0x15, 0x08,             /* Usage Selector 0x0815 */
    0x81, 0x00,                   /* Input Data, Array, Absolute */
    0xC0,                         /* End Collection */
    0x0A, 0xB1, 0x04,             /* Usage Data: Human presence */
    0x15, 0x00,                   /* Logical Minimum 0 */
    0x25, 0x01,                   /* Logical Maximum 1 */
    0x75, 0x08,                   /* Report Size 8 */
    0x95, 0x01,                   /* Report Count 1 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0x0A, 0xB2, 0x04,             /* Usage Data: Proximity range */
    0x16, 0x01, 0x80,             /* Logical Minimum -32767 */
    0x26, 0xFF, 0x7F,             /* Logical Maximum 32767 */
    0x75, 0x10,                   /* Report Size 16 */
    0x95, 0x01,                   /* Report Count 1 */
    0x55, 0x0D,                   /* Unit Exponent -3 */
    0x81, 0x02,                   /* Input Data, Variable, Absolute */
    0xC0,                         /* End Collection */
    0xC0,                         /* End Collection */
};
