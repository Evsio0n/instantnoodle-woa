// OnePlus 8 BQ27541. Release open-drain lines between transfers; never program
// gauge flash, the fast-charge MCU, a regulator limit, or a charger register.
#include <Uefi.h>
#include "BatteryGauge.h"
static EFI_BOOT_SERVICES *boot;
static volatile UINT32 *const pins[2]={(VOID*)0x0f530000UL,(VOID*)0x0f531000UL};
static UINT32 saved[2];
static VOID barrier(VOID){__asm__ volatile("dsb osh":::"memory");}
static VOID line(UINTN i,BOOLEAN released){
 if(!released){pins[i][1]=0;barrier();}
 pins[i][0]=released?3:0x203;barrier();
}
static BOOLEAN clockUp(VOID){
 line(1,TRUE);
 for(UINTN n=0;n<2500;n++){if(pins[1][1]&1)return TRUE;boot->Stall(10);}
 return FALSE;
}
static BOOLEAN start(VOID){
 line(0,TRUE);if(!clockUp()||!(pins[0][1]&1))return FALSE;
 boot->Stall(4);line(0,FALSE);boot->Stall(4);line(1,FALSE);return TRUE;
}
static VOID stop(VOID){
 line(1,FALSE);line(0,FALSE);boot->Stall(4);
 if(clockUp())boot->Stall(4);line(0,TRUE);boot->Stall(4);
}
static BOOLEAN bit(BOOLEAN one,UINT8 *received){
 line(0,one);boot->Stall(4);if(!clockUp())return FALSE;
 boot->Stall(4);*received=(UINT8)(pins[0][1]&1);line(1,FALSE);return TRUE;
}
static BOOLEAN send(UINT8 data){
 UINT8 in;for(UINTN i=0;i<8;i++,data<<=1)if(!bit((data&0x80)!=0,&in))return FALSE;
 return bit(TRUE,&in)&&!in;
}
static BOOLEAN recv(BOOLEAN last,UINT8 *v){
 UINT8 data=0,b;
 for(UINTN i=0;i<8;i++){if(!bit(TRUE,&b))return FALSE;data=(UINT8)((data<<1)|b);}
 if(!bit(last,&b))return FALSE;*v=data;return TRUE;
}
static BOOLEAN word(UINT8 reg,UINT16 *v){
 UINT8 lo=0,hi=0;
 BOOLEAN ok=start()&&send(0xaa)&&send(reg)&&start()&&send(0xab)&&recv(FALSE,&lo)&&recv(TRUE,&hi);
 stop();if(ok)*v=(UINT16)(lo|((UINT16)hi<<8));return ok;
}
EFI_STATUS SampleBoardPower(EFI_BOOT_SERVICES *bs,POWER_SAMPLE *p){
 boot=bs;bs->SetMem(p,sizeof(*p),0);
 // This image has no Windows SE16 I2C owner. Relinquish the bootloader's mux
 // on return, including sensor NACK and timeout paths.
 for(UINTN i=0;i<2;i++){
  saved[i]=pins[i][0];
  if((saved[i]&0x200)||((saved[i]>>2)&15)>1)return EFI_ACCESS_DENIED;
 }
 EFI_STATUS status=EFI_DEVICE_ERROR;
 line(0,TRUE);line(1,TRUE);bs->Stall(10);
 if(!((pins[0][1]&1)&&(pins[1][1]&1)))goto done;
 BOOLEAN cmd=start()&&send(0xaa)&&send(0x00)&&send(0x01)&&send(0x00);
 stop();if(!cmd)goto done;bs->Stall(100);
 if(!word(0,&p->type)||p->type!=0x0541){status=EFI_UNSUPPORTED;goto done;}
 if(!word(0x2c,&p->soc)||!word(0x08,&p->mv)||!word(0x14,&p->ma)||
    !word(0x10,&p->remaining)||!word(0x12,&p->full)||!word(0x3c,&p->design)||
    !word(0x2a,&p->cycles)||!word(0x06,&p->temp))goto done;
 if(p->soc>100||p->mv<2500||p->mv>4600||p->full<500||p->full>8000||
    p->design<500||p->design>8000||p->remaining>p->full+4||p->temp<2300||p->temp>3700){
  status=EFI_COMPROMISED_DATA;goto done;
 }
 status=EFI_SUCCESS;
done:
 line(0,TRUE);line(1,TRUE);
 for(UINTN i=0;i<2;i++){pins[i][0]=saved[i];barrier();}
 if(!EFI_ERROR(status))status=ReadChargerSources(bs,p);
 return status;
}
