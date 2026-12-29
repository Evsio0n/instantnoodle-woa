//  native Windows buttons. Replaces PWAK in RAM only.
DefinitionBlock ("","SSDT",2,"OP8MU ","OP8KWAKE",1) {
 Scope (\_SB) {
  Device (PWAK) {
   Name (_HID,"OPN0B10")
   Name (_UID,One)
   Name (_CRS,ResourceTemplate(){
    Memory32Fixed(ReadWrite,0x0c6d0000,0x10c)
    Memory32Fixed(ReadWrite,0x0c790000,0x10c)
    Memory32Fixed(ReadWrite,0x0c7a0000,0x10c)
    Interrupt(ResourceConsumer,Level,ActiveHigh,SharedAndWake,,,){513}
   })
   Method (_S0W,0,NotSerialized){Return(3)}
   // PAD
  }
 }
}
