// Firmware must provide the three resolved SPMI observer MMIO windows and
// the preflight mask in Op8KeyResources.aslinc before this table is compiled.
// A missing file is a build error. The checked-in example leaves all keys off.
#include "Op8KeyResources.aslinc"
DefinitionBlock ("","SSDT",2,"OP8MU ","OP8KEYS ",1) {
 External (\_SB.SPMI, DeviceObj)
 Scope (\_SB) {
  Device (OPWR) { Name (_HID,EisaId("PNP0C0C")) Name (_UID,0x81) }
  Device (OBTN) { Name (_HID,"OPN0B01") Name (_CID,EisaId("PNP0C40")) Name (_UID,One) }
 }
 Scope (\_SB.SPMI) {
  Name (_WDG,Buffer(){0xd1,0x3,0x3e,0xa4,0x48,0x98,0xf3,0x46,0x91,0xc0,0x89,0x1c,0x15,0x9b,0x7f,0xa7,0x4b,0x42,0x1,0x0})
  Name (KENA,OP8_KEY_MASK)
  Name (HAVE,Zero) Name (PREV,Zero) Name (STAB,Zero) Name (ARMD,Zero)

  OperationRegion (R000,SystemMemory,OP8_PON_OBSERVER,0x20)
  Field(R000,DWordAcc,NoLock,Preserve) { C000,32,Offset(8),S000,32,Offset(0x18),D000,32 }
  Method(K000,0,Serialized) {
   C000=0x08000100
   Local0=100
   While(Local0) {
    Local1=S000
    If(And(Local1,0x0E)) { Return(0xFF) }
    If(And(Local1,One)) { Return(And(D000,One)) }
    Stall(One)
    Decrement(Local0)
   }
   Return(0xFF)
  }

  OperationRegion (R001,SystemMemory,OP8_UP_OBSERVER,0x20)
  Field(R001,DWordAcc,NoLock,Preserve) { C001,32,Offset(8),S001,32,Offset(0x18),D001,32 }
  Method(K001,0,Serialized) {
   C001=0x08000100
   Local0=100
   While(Local0) {
    Local1=S001
    If(And(Local1,0x0E)) { Return(0xFF) }
    If(And(Local1,One)) { Return(And(D001,One)) }
    Stall(One)
    Decrement(Local0)
   }
   Return(0xFF)
  }

  OperationRegion (R002,SystemMemory,OP8_DOWN_OBSERVER,0x20)
  Field(R002,DWordAcc,NoLock,Preserve) { C002,32,Offset(8),S002,32,Offset(0x18),D002,32 }
  Method(K002,0,Serialized) {
   C002=0x08000100
   Local0=100
   While(Local0) {
    Local1=S002
    If(And(Local1,0x0E)) { Return(0xFF) }
    If(And(Local1,One)) { Return(And(D002,One)) }
    Stall(One)
    Decrement(Local0)
   }
   Return(0xFF)
  }

  Method(WQKB,1,Serialized) {
   Local0=Zero
   Local1=Zero
   If(And(KENA,One)) {Local2=K000() If (Local2 != 0xFF) {Local0 |= One Local1 |= Local2} }
   If(And(KENA,2)) {Local2=K001() If (Local2 != 0xFF) {Local0 |= 2 If (!Local2) {Local1 |= 2}} }
   If(And(KENA,4)) {Local2=K002() If (Local2 != 0xFF) {Local0 |= 4 If (!Local2) {Local1 |= 4}} }
   // Arm after an observed release. A held-at-start or failed read cannot generate a power action.
   If(And(Local0,One)) {
    Local2=And(Local1,One)
    If(HAVE && (PREV == Local2)) {
     If(!Local2) {
      If(ARMD && STAB) {Notify(\_SB.OPWR,0x80)}
      ARMD=One
     }
     STAB=Local2
    }
    HAVE=One
    PREV=Local2
   } Else { HAVE=Zero ARMD=Zero STAB=Zero }
   Local3=Buffer(4){0x4F,0x38,0,0}
   Local3[2]=Local0
   Local3[3]=Local1
   Return(Local3)
  }
 }
}
