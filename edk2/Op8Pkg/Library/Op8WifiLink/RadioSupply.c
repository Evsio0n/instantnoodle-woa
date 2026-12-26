/* SPDX-License-Identifier: MIT */
// RadioSupply.c -- supply votes of the two PCIe links through the firmware's own CmdDb and Rpmh protocols.
// Built with OP8_RPMH_CLIENT "op8_wcn" for Wi-Fi and Bluetooth and "op8_mdm" for the modem. The name is only a label:
// the Rpmh driver keeps one vote per resource.
#include <Uefi.h>
#ifndef OP8_RPMH_CLIENT
#define OP8_RPMH_CLIENT "op8_wcn"
#endif
typedef struct CmdDb CmdDb;
struct CmdDb {
  UINT64 revision;
  VOID *query;
  EFI_STATUS (EFIAPI *address)(CmdDb *, CONST CHAR8 *, UINT32 *);
};
typedef struct {
  UINT64 revision;
  VOID *init;
  EFI_STATUS (EFIAPI *valid)(UINT32, BOOLEAN *);
  VOID *numCommands, *createInternal, *createExplicit;
  EFI_STATUS (EFIAPI *create)(UINT32, CONST CHAR8 *, VOID **);
  VOID *invalidate, *callback, *destroy, *find, *churnAll;
  EFI_STATUS (EFIAPI *churn)(VOID *, UINT32);
  VOID *finish, *finishSleep, *issueSet, *invalidateSleep, *invalidateWake, *read;
  EFI_STATUS (EFIAPI *issue)(VOID *, UINT32, BOOLEAN, UINT32, UINT32, UINT32 *);
} Rpmh;
static EFI_GUID dbGuid = {0x1c34f691,0xd33d,0x4e14,{0xb8,0xf8,0x32,0xc6,0xc0,0x29,0xe9,0x5b}};
static EFI_GUID rpmGuid = {0xe1d0b573,0xf29f,0x495d,{0x93,0x52,0xca,0x0d,0xd4,0x2a,0x0a,0x74}};


static CmdDb *db;static Rpmh *rpm;static VOID *handle;
EFI_STATUS OpenRadioVotes(EFI_BOOT_SERVICES *bs){
 BOOLEAN valid=FALSE;EFI_STATUS s=bs->LocateProtocol(&dbGuid,NULL,(VOID**)&db);if(EFI_ERROR(s))return s;
 s=bs->LocateProtocol(&rpmGuid,NULL,(VOID**)&rpm);if(EFI_ERROR(s))return s;
 if(db->revision!=0x10000||rpm->revision!=0x10001||EFI_ERROR(rpm->valid(2,&valid))||!valid)return EFI_UNSUPPORTED;
 return rpm->create(2,OP8_RPMH_CLIENT, &handle);
}
static EFI_STATUS SendVote(UINT32 reg,UINT32 v){
 UINT32 req=0;EFI_STATUS s=rpm->issue(handle,0,TRUE,reg,v,&req);if(!EFI_ERROR(s)&&req)s=rpm->churn(handle,req);return s;
}
EFI_STATUS RadioVote(CONST CHAR8*n,UINT32 mv,BOOLEAN on){
 UINT32 a=0;if(!handle||EFI_ERROR(db->address(db,n,&a))||((a>>16)&15)!=4)return EFI_NOT_FOUND;
 if(!on)return SendVote(a+4,0);
 EFI_STATUS s=SendVote(a,mv);if(!EFI_ERROR(s)&&n[0]=='l')s=SendVote(a+8,7);
 if(!EFI_ERROR(s))s=SendVote(a+4,1);return s;
}
EFI_STATUS RadioBcm(BOOLEAN on){
 UINT32 a=0;if(!handle||EFI_ERROR(db->address(db,"SN12",&a))||((a>>16)&15)!=5)return EFI_NOT_FOUND;
 return SendVote(a,on?((1u<<30)|(1u<<29)|(1u<<14)|1):1u<<30);
}
