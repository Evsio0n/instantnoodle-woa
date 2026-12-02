#ifndef OP8_BATTERY_GAUGE_H
#define OP8_BATTERY_GAUGE_H
#include <Uefi.h>
typedef struct {
 UINT16 type,soc,mv,ma,remaining,full,design,cycles,temp;
 UINT8 usbin,charger;UINT32 usbObserver,chargerObserver;
} POWER_SAMPLE;
EFI_STATUS SampleBoardPower(EFI_BOOT_SERVICES*,POWER_SAMPLE*);
EFI_STATUS ReadChargerSources(EFI_BOOT_SERVICES*,POWER_SAMPLE*);
EFI_STATUS PublishBoardPower(EFI_BOOT_SERVICES*,POWER_SAMPLE*);
#endif
