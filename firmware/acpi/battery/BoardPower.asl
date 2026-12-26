DefinitionBlock ("","SSDT",2,"OP8MU ","OP8POWER",1)
{
 Scope (\_SB) {
 Device (BMON) {
  Name (_HID, "OPN0B08") Name (_UID, One)
  Name (_CRS,ResourceTemplate () {
   Memory32Fixed(ReadWrite,0x0F530000,8)
   Memory32Fixed(ReadWrite,0x0F531000,8)
  })
  OperationRegion (SDAP,SystemMemory,0x0F530000,8)
  Field (SDAP,DWordAcc,NoLock,Preserve){DACF,32,DADT,32}
  OperationRegion (SCLP,SystemMemory,0x0F531000,8)
  Field (SCLP,DWordAcc,NoLock,Preserve){CLCF,32,CLDT,32}
  OperationRegion (UOBS,SystemMemory,0xBAF00180,0x20)
  Field (UOBS,DWordAcc,NoLock,Preserve){UCMD,32,Offset(8),USTS,32,Offset(0x18),UDAT,32}
  OperationRegion (COBS,SystemMemory,0xBAF00280,0x20)
  Field (COBS,DWordAcc,NoLock,Preserve){CCMD,32,Offset(8),CSTS,32,Offset(0x18),CDAT,32}
  Name (DSGN,0xBAD10001) Name (FULL,0xBAD10002) Name (CYCL,0xBAD10003)
  Name (RMNG,0xBAD10004) Name (VOLT,0xBAD10005) Name (CURR,0xBAD10006)
  Name (ACON,0xBAD10007) Name (CHGS,0xBAD10008)
  Name (MTIM,Zero) Name (GOOD,Zero) Name (TRIP,Zero)
  Name (PSTA,0xFF) Name (PCAP,0xFFFFFFFF) Name (PACS,0xFF)
  Name (PFCC,0xFFFFFFFF) Name (PCYC,0xFFFFFFFF)
  Method (CKHI,0,Serialized){
   CLCF=3
   Local0=Timer
   While (!(CLDT & One)){
    If ((Timer-Local0)>250000){Return(Zero)}
    Stall(4)
   }
   Return(One)
  }
  Method (XACT,1,Serialized){
   // Only predefined sealed-access gauge queries may reach this method.
   If(Arg0!=0x08 && Arg0!=0x10 && Arg0!=0x12 && Arg0!=0x14 && Arg0!=0x2A){Return(0xFFFFFFFF)}

   DACF=3
   If (!CKHI() || !(DADT & One)){Return(0xFFFFFFFF)}
   Stall(4) DADT=0 DACF=0x203 Stall(4) CLCF=0x203

   Local0=0xAA
   Local1=8
   While(Local1){
    If(Local0 & 0x80){DACF=3}Else{DADT=0 DACF=0x203}
    Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4) CLCF=0x203
    Local0 <<= 1
    Decrement(Local1)
   }
   DACF=3 Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4)
   Local2=DADT & One
   CLCF=0x203
   If(Local2){Return(0xFFFFFFFF)}

   Local0=Arg0
   Local1=8
   While(Local1){
    If(Local0 & 0x80){DACF=3}Else{DADT=0 DACF=0x203}
    Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4) CLCF=0x203
    Local0 <<= 1
    Decrement(Local1)
   }
   DACF=3 Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4)
   Local2=DADT & One
   CLCF=0x203
   If(Local2){Return(0xFFFFFFFF)}

   DACF=3
   If (!CKHI() || !(DADT & One)){Return(0xFFFFFFFF)}
   Stall(4) DADT=0 DACF=0x203 Stall(4) CLCF=0x203

   Local0=0xAB
   Local1=8
   While(Local1){
    If(Local0 & 0x80){DACF=3}Else{DADT=0 DACF=0x203}
    Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4) CLCF=0x203
    Local0 <<= 1
    Decrement(Local1)
   }
   DACF=3 Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4)
   Local2=DADT & One
   CLCF=0x203
   If(Local2){Return(0xFFFFFFFF)}

   DACF=3 Local0=Zero Local1=8
   While(Local1){
    Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4)
    Local0=(Local0<<1)|(DADT & One)
    CLCF=0x203 Decrement(Local1)
   }
   DADT=0 DACF=0x203
   Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4) CLCF=0x203
   Local3=Local0

   DACF=3 Local0=Zero Local1=8
   While(Local1){
    Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4)
    Local0=(Local0<<1)|(DADT & One)
    CLCF=0x203 Decrement(Local1)
   }
   DACF=3
   Stall(4) If(!CKHI()){Return(0xFFFFFFFF)} Stall(4) CLCF=0x203
   Return(Local3 | (Local0 << 8))

  }
  Method (GWRD,1,Serialized){
   Local0=DACF Local1=CLCF
   If ((Local0 & 0x200)||(Local1 & 0x200)||((Local0&0x3C)>4)||((Local1&0x3C)>4)){Return(0xFFFFFFFF)}
   DACF=3 CLCF=3 Stall(10)
   Local2=0xFFFFFFFF
   If((DADT&One)&&(CLDT&One)){
    Local2=XACT(Arg0)
    CLCF=0x203 DADT=0 DACF=0x203 Stall(4)
    If(CKHI()){Stall(4)}
    DACF=3 Stall(4)
   }
   DACF=Local0 CLCF=Local1
   Return(Local2)
  }
  Method(UGET,0,Serialized){
   UCMD=0x8000100
   Local0=100
   While(Local0){Local1=USTS If(Local1&0x0E){Return(0xFF)} If(Local1&One){Return(((UDAT >> 4) & One))} Stall(One) Decrement(Local0)}
   Return(0xFF)
  }
  Method(CGET,0,Serialized){
   CCMD=0x8000060
   Local0=100
   While(Local0){Local1=CSTS If(Local1&0x0E){Return(0xFF)} If(Local1&One){Return((CDAT & 7))} Stall(One) Decrement(Local0)}
   Return(0xFF)
  }

  Method (SNAP,0,Serialized){
   If (MTIM && ((Timer-MTIM)<20000000)){Return(GOOD)}
   MTIM=Timer
   Local0=UGET() If (Local0<=One){ACON=Local0}
   Local1=CGET() If (Local1<=7){CHGS=Local1}
   Local2=GWRD(0x08)
   If(Local2<2500||Local2>4600){GOOD=Zero Return(Zero)}
   Local3=GWRD(0x10) Local4=GWRD(0x14)
   If(Local3>FULL+4||Local4>0xFFFF){GOOD=Zero Return(Zero)}
   VOLT=Local2 RMNG=Local3 CURR=Local4 GOOD=One
   If(ACON && CHGS==5){
    Local5=GWRD(0x12) Local6=GWRD(0x2A)
    If(Local5>=500 && Local5<=8000 && Local5>=RMNG && Local6<0xFFFF){FULL=Local5 CYCL=Local6}
   }
   Return(One)
  }
  Method (STAT,0,NotSerialized){
   If(CURR & 0x8000){Return(One)}
   If(!ACON){Return(One)}
   If(CHGS>=1 && CHGS<=4){Return(2)}
   Return(Zero)
  }
  Method (MWHT,1,NotSerialized){Return((Arg0*387)/100)}
  Method (POLL,0,Serialized){
   SNAP()
   If(PACS!=ACON){PACS=ACON Notify(\_SB.ACAD,0x80)}
   If(!GOOD){Return(Zero)}
   If(PFCC!=FULL || PCYC!=CYCL){PFCC=FULL PCYC=CYCL Notify(\_SB.BAT0,0x81)}
   Local0=STAT() Local1=MWHT(RMNG)
   If(PSTA!=Local0 || PCAP==0xFFFFFFFF ||
      ((Local1+38)<PCAP)||((PCAP+38)<Local1)||
      (TRIP && ((PCAP<TRIP)!=(Local1<TRIP)))){
    PSTA=Local0 PCAP=Local1 Notify(\_SB.BAT0,0x80)
   }
   Return(Zero)
  }
 }
 Device (ACAD){
  Name(_HID,"ACPI0003") Name(_UID,One)
  Method(_PSR,0,Serialized){\_SB.BMON.SNAP() Return(\_SB.BMON.ACON)}
 }
 Device (BAT0){
  Name (_HID,EisaId("PNP0C0A")) Name (_UID,One) Name (_STA,0x1F)
  Method (_BIX,0,Serialized){
   \_SB.BMON.SNAP()
   Local0=Package(20){0,0,0,0,1,3870,0,0,0,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF,4,4,"IN2010 battery","","LION","OnePlus"}
   Local1=\_SB.BMON.MWHT(\_SB.BMON.DSGN)
   Local0[2]=Local1 Local0[3]=\_SB.BMON.MWHT(\_SB.BMON.FULL)
   Local0[6]=Local1/10 Local0[7]=Local1/50 Local0[8]=\_SB.BMON.CYCL
   Return(Local0)
  }
  Method (_BST,0,Serialized){
   Local0=Package(4){0,0xFFFFFFFF,0xFFFFFFFF,0xFFFFFFFF}
   If(\_SB.BMON.SNAP()){
    Local1=\_SB.BMON.CURR
    If(Local1 & 0x8000){Local1=0x10000-Local1}
    Local0[0]=\_SB.BMON.STAT()
    Local0[1]=(Local1*\_SB.BMON.VOLT)/1000
    Local0[2]=\_SB.BMON.MWHT(\_SB.BMON.RMNG)
    Local0[3]=\_SB.BMON.VOLT
   }
   Return(Local0)
  }
  Method(_BTP,1,Serialized){\_SB.BMON.TRIP=Arg0}
 }
 }
}
