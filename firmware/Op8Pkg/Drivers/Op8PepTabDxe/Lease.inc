/* SPDX-License-Identifier: MIT */
/* Serialized DXE path. Failure to install the
 * optional companion SSDT retains firmware votes on the Windows side. */
#include <Protocol/AcpiTable.h>
static BOOLEAN installed;
/* No release-edge evidence on this boot
 * unless both the PON SSDT and the PDC enable readback succeeded. */
static UINT32 keyRoute[6];
VOID Op8SetKeyRoute(UINT32 cfg,UINT32 enabled)
{
    if (installed || (cfg&7)!=4 || enabled==MAX_UINT32 || !(enabled&2)) return;
    keyRoute[0]=1;keyRoute[1]=513;keyRoute[2]=13;
    keyRoute[3]=cfg&7;keyRoute[4]=enabled&2;keyRoute[5]=0x0c6d0000u;
}
/* No accepted video handoff means all zeros. */
static UINT32 video[10];
VOID Op8SetVideoHandoff(CONST UINT32 *values)
{
    if (!installed) for (UINTN i=0;i<10;i++) video[i]=values?values[i]:0;
}
BOOLEAN Op8PowerTableInstalled(VOID) { return installed; }
VOID Op8PublishM1(EFI_BOOT_SERVICES *bs,BOOLEAN parent,UINT32 bits)
{
    static EFI_GUID acpiGuid=EFI_ACPI_TABLE_PROTOCOL_GUID;
    extern CONST VOID *Op8ArcHandoff(VOID);
    static BOOLEAN ready,holdReturned;
    static UINT32 transfer;
    static UINT8 table[]={
#include "M1LeaseBytes.inc"
    };
    if (installed || !bs) return;
    if (parent) ready=TRUE;
    else {transfer=bits;holdReturned=TRUE;}
    CONST VOID *state=Op8ArcHandoff();
    if (!ready || !holdReturned || !state || (transfer!=0 && transfer!=1 && transfer!=3)) return;
    /* Cache inspection can decline independently. */
    extern VOID Op8DisplayFloor(EFI_BOOT_SERVICES *,UINT32 *,UINT32 *,UINT32 *,UINT32 *,UINT32 *,UINT32 *);
    UINT32 baseline[14],mixed[18],tcuBus[14],gpuBus[20],ufsBus[16];
    UINT32 rootRows[64];
    Op8DisplayFloor(bs,baseline,mixed,tcuBus,gpuBus,ufsBus,rootRows);
    extern VOID Op8VideoPilFloor(EFI_BOOT_SERVICES *,UINT32 *);
    Op8VideoPilFloor(bs,mixed);
    /* Always replace the sentinel, including
     * profiles with no early cache access. They publish sixteen zeros. */
    extern CONST UINT32 *Op8ArcPrior(VOID);
    bs->CopyMem(table+131,(VOID *)Op8ArcPrior(),16*sizeof(UINT32));
    bs->CopyMem(table+694,rootRows,sizeof(rootRows));
    bs->CopyMem(table+510,ufsBus,sizeof(ufsBus));
    bs->CopyMem(table+416,gpuBus,sizeof(gpuBus));
    bs->CopyMem(table+587,tcuBus,sizeof(tcuBus));
    bs->CopyMem(table+330,mixed,sizeof(mixed));
    extern VOID Op8VideoTrace(UINT8 *);
    Op8VideoTrace(table+983);
    bs->CopyMem(table+260,baseline,sizeof(baseline));
    bs->CopyMem(table+77,(VOID *)state,40);
    bs->CopyMem(table+655,keyRoute,sizeof(keyRoute));
    bs->CopyMem(table+207,video,sizeof(video));
    EFI_ACPI_TABLE_PROTOCOL *acpi=NULL;
    if (EFI_ERROR(bs->LocateProtocol(&acpiGuid,NULL,(VOID **)&acpi)) ||
        !acpi || !acpi->InstallAcpiTable) return;
    table[959]=(UINT8)transfer;
    table[9]=0;
    UINT8 sum=0;
    for (UINTN i=0;i<sizeof(table);i++) sum+=table[i];
    table[9]=(UINT8)(0-sum);
    UINTN key=0;
    installed=!EFI_ERROR(acpi->InstallAcpiTable(acpi,table,sizeof(table),&key));
}

/* Use in the RAM firmware build only.
 * HLOS1 is a shared AP vote. Only an observed transition with a successful
 * associated hold may cross the handoff. Never transfer TCU or GPU CX. */
static UINT32 Op8BeforeM1Clk,Op8BeforeM1Gds,Op8M1Bits;
static UINT32 Op8ReadM1(UINTN addr)
{
    __asm__ volatile("dsb sy" ::: "memory");
    UINT32 word=*(volatile UINT32 *)addr;
    __asm__ volatile("dsb sy" ::: "memory");
    return word;
}
static VOID Op8MmuBegin(VOID)
{
    Op8M1Bits=0;
    Op8BeforeM1Clk=Op8ReadM1(0x0017d000u);
    Op8BeforeM1Gds=Op8ReadM1(0x0017d03cu);
}
static VOID Op8MmuEnd(BOOLEAN held,BOOLEAN domain)
{
    if (!held || Op8BeforeM1Clk==0xffffffffu || Op8BeforeM1Gds==0xffffffffu) return;
    UINT32 clk=Op8ReadM1(0x0017d000u),gds=Op8ReadM1(0x0017d03cu);
    /* Match the XBL CBCR FSM test here
     * as well as at EBS and D0. Grant only stable post-vote state. */
    if (!(clk&1u) || ((clk>>28)|2u)!=2u || (gds&0x80000007u)!=0x80000000u ||
        clk!=Op8ReadM1(0x0017d000u) || gds!=Op8ReadM1(0x0017d03cu)) return;
    if ((Op8BeforeM1Clk&1)==0) Op8M1Bits|=1;
    if (domain && (Op8BeforeM1Gds&7)==1 && (Op8M1Bits&1)) Op8M1Bits|=2;
}
UINT32 Op8LeaseBits(VOID) { return Op8M1Bits; }
