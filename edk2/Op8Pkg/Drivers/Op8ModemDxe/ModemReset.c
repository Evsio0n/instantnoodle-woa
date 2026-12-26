/* SPDX-License-Identifier: MIT */
// ModemReset.c -- warm reset of the modem through the PON block of its own power chip. The SPMI accessors are those of this
// project's XNU loader.
#include <Uefi.h>
static EFI_BOOT_SERVICES *boot;
typedef struct {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *Get)(UINT32,UINT32,UINT8 *);
  EFI_STATUS (EFIAPI *Set)(UINT32,UINT32,UINT8,UINT8);
} PON_PROTOCOL;
#define SPMI_CORE        0x0c440000ULL         /* which peripheral each channel is (0x900 + 4n, [19:8]) */
#define SPMI_CNFG        0x0c40a000ULL         /* which system writes through channel n (0x700 + 4n, [2:0]) */
#define SPMI_OBSERVER    0x0e600000ULL         /* reads: 0x80 per channel */
#define SPMI_CHNLS       0x0c600000ULL         /* writes: 0x10000 per channel */

static int
spmi_done(UINT64 ch)
{
	for (int i = 0; i < 2000; i++) {
		UINT32 st = *(volatile UINT32 *)(ch + 0x08);

		if (st & 1) {
			return (st & 0xe) == 0;         /* done, and not failed, denied or dropped */
		}
		boot->Stall(1);
	}
	return 0;
}

static int
pon_reg(int ch, UINT8 reg, int write, UINT8 *value)
{
	UINT64 r = SPMI_OBSERVER + 0x80ULL * (UINT64)ch, w = SPMI_CHNLS + 0x10000ULL * (UINT64)ch;

	if (write) {
		*(volatile UINT32 *)(w + 0x10) = *value;
		*(volatile UINT32 *)(w + 0x00) = (UINT32)reg << 4;              /* register write, 1 byte */
		if (!spmi_done(w)) {
			return 0;
		}
	}
	*(volatile UINT32 *)(r + 0x00) = 1u << 27 | (UINT32)reg << 4;        /* register read, 1 byte */
	if (!spmi_done(r)) {
		return 0;
	}
	if (write) {
		return (UINT8)*(volatile UINT32 *)(r + 0x18) == *value;          /* read back */
	}
	*value = (UINT8)*(volatile UINT32 *)(r + 0x18);
	return 1;
}

/* the arbiter's channel for peripheral id (slave << 8 | peripheral), -1: none (or not the OnePlus 8);
 * writable: only one this system (apps, 0) owns */
static int
spmi_channel(UINT32 id, int writable)
{
	if ((*(volatile UINT32 *)SPMI_CORE >> 28) != 5) {
		return -1;
	}
	for (int n = 0; n < 512; n++) {
		UINT32 map = *(volatile UINT32 *)(SPMI_CORE + 0x900 + 4 * (UINT64)n);

		if (map != 0 && ((map >> 8) & 0xfff) == id &&
		    (!writable || (*(volatile UINT32 *)(SPMI_CNFG + 0x700 + 4 * (UINT64)n) & 7) == 0)) {
			return n;
		}
	}
	return -1;
}
// The modem's power chip (PMX55), SID 8, PON. Channels that the application processor does not own are refused.
EFI_STATUS ResetBoardModem(EFI_BOOT_SERVICES *services) {
  boot=services;
  const int ch=spmi_channel(0x808,1);
  UINT8 type=0,oldCtl=0,oldEnable=0;
  if(ch<0 || !pon_reg(ch,4,0,&type) || type!=1 ||
     !pon_reg(ch,0x62,0,&oldCtl) || !pon_reg(ch,0x63,0,&oldEnable)) return EFI_UNSUPPORTED;
  UINT8 disabled=oldEnable & 0x7f, warm=(oldCtl & 0xf0)|1, enabled=disabled|0x80;
  EFI_STATUS status=EFI_DEVICE_ERROR;
  if (pon_reg(ch,0x63,1,&disabled)) {
    boot->Stall(500);
    if (pon_reg(ch,0x62,1,&warm) && pon_reg(ch,0x63,1,&enabled)) {
      boot->Stall(500);
      UINT64 w=SPMI_CHNLS + 0x10000ULL*(UINT64)ch;
      *(volatile UINT32 *)(w+0x10)=0xa5;  // GO is a strobe, never reissue for readback.
      *(volatile UINT32 *)w=0x64<<4;
      if(spmi_done(w)) status=EFI_SUCCESS;
      boot->Stall(150000);
    }
  }
  if (!pon_reg(ch,0x63,1,&disabled)) return EFI_DEVICE_ERROR;
  boot->Stall(500);
  if(!pon_reg(ch,0x62,1,&oldCtl)||!pon_reg(ch,0x63,1,&oldEnable)) return EFI_DEVICE_ERROR;
  return status;
}
