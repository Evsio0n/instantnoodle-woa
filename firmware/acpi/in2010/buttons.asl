//  ACPI0011. Keep board relocation markers and BMON poll.
DefinitionBlock ("","SSDT",2,"OP8MU ","OP8KEYS ",1) {
 External (\_SB.SPMI, DeviceObj)
 External (\_SB.BMON.POLL, MethodObj)
 External (\_SB.PWAK, DeviceObj)
 Scope (\_SB.SPMI) {
  Name (_WDG,Buffer(){0xd1,0x3,0x3e,0xa4,0x48,0x98,0xf3,0x46,0x91,0xc0,0x89,0x1c,0x15,0x9b,0x7f,0xa7,0x4b,0x42,0x1,0x0})
  Name (BPTM,Zero)
  Name (KENA,0xA7)
  Name (KRES,Package(){0xbae10080,0xbae10180,0xbae10280})
  Method(WQKB,1,Serialized) {
   If ((Timer-BPTM)>20000000) {
    BPTM=Timer
    If (CondRefOf(\_SB.BMON.POLL)) { \_SB.BMON.POLL() }
   }
   Return(Buffer(4){0x4F,0x38,0,0})
  }
 }
 Scope (\_SB) {
  Device (KBTN) {
   Name (_HID,"ACPI0011")
   Name (_UID,One)
   Name (_DEP,Package(){\_SB.PWAK})
   Method (_STA,0,NotSerialized){
    If ((\_SB.SPMI.KENA & 7)==7){Return(15)}
    Return(Zero)
   }
   Name (_CRS,ResourceTemplate(){
    GpioInt(Edge,ActiveBoth,ExclusiveAndWake,PullDefault,5000,"\\_SB.PWAK",0,ResourceConsumer){0}
    GpioInt(Edge,ActiveBoth,Exclusive,PullDefault,1500,"\\_SB.PWAK",0,ResourceConsumer){1}
    GpioInt(Edge,ActiveBoth,Exclusive,PullDefault,1500,"\\_SB.PWAK",0,ResourceConsumer){2}
   })
   Name (_DSD,Package(){
    ToUUID("FA6BD625-9CE8-470D-A2C7-B3CA36C4282E"),
    Package(){
     Package(){0,1,0,1,0x0D},
     Package(){1,0,1,1,0x81},
     Package(){1,1,1,0x0C,0xE9},
     Package(){1,2,1,0x0C,0xEA}
    }
   })
   // PAD
  }
 }
}
