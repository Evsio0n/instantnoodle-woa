/* SPDX-License-Identifier: MIT */
/* Packed touch reports and matching VHF descriptor. */
#ifndef SY771_REPORT_H
#define SY771_REPORT_H
#define MAX_CONTACTS 10
#pragma pack(push, 1)

typedef struct {
    UCHAR flags, id;
    USHORT x, y;
} FINGER;

typedef struct {
    UCHAR id;
    FINGER fingers[MAX_CONTACTS];
    USHORT time;
    UCHAR count;
} FRAME;

#pragma pack(pop)
extern UCHAR ReportDescriptor[873];
#endif
