#include <Uefi.h>
#include <Protocol/AcpiTable.h>
#include "BatteryGauge.h"
#include "PowerTable.h"
static BOOLEAN replace32(UINT8 *p,UINTN n,UINT32 from,UINT32 to){
 UINTN hit=0,at=0;
 for(UINTN i=1;i+4<=n;i++){
  if(p[i-1]!=0x0c)continue;
  if((p[i]==(UINT8)from)&&(p[i+1]==(UINT8)(from>>8))&&(p[i+2]==(UINT8)(from>>16))&&(p[i+3]==(UINT8)(from>>24))){hit++;at=i;}
 }
 if(hit!=1)return FALSE;
 for(UINTN i=0;i<4;i++)p[at+i]=(UINT8)(to>>(8*i));
 return TRUE;
}
EFI_STATUS PublishBoardPower(EFI_BOOT_SERVICES *bs,POWER_SAMPLE *sample){
 EFI_STATUS s=SampleBoardPower(bs,sample);if(EFI_ERROR(s))return s;
 static UINT8 table[sizeof(powerTable)];
 bs->CopyMem(table,(VOID*)powerTable,sizeof(table));
 UINT32 live[]={sample->design,sample->full,sample->cycles,sample->remaining,sample->mv,sample->ma,(sample->usbin>>4)&1,sample->charger&7};
 for(UINTN i=0;i<8;i++)if(!replace32(table,sizeof(table),0xbad10001u+(UINT32)i,live[i]))return EFI_COMPROMISED_DATA;
 if(!replace32(table,sizeof(table),0xbaf00180u,sample->usbObserver)||!replace32(table,sizeof(table),0xbaf00280u,sample->chargerObserver))return EFI_COMPROMISED_DATA;
 table[9]=0;UINT8 sum=0;for(UINTN i=0;i<sizeof(table);i++)sum+=table[i];table[9]=(UINT8)(0-sum);
 EFI_GUID id=EFI_ACPI_TABLE_PROTOCOL_GUID;EFI_ACPI_TABLE_PROTOCOL *acpi=NULL;UINTN key;
 s=bs->LocateProtocol(&id,NULL,(VOID**)&acpi);
 if(!EFI_ERROR(s))s=acpi->InstallAcpiTable(acpi,table,sizeof(table),&key);
 return s;
}
