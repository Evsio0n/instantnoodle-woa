DefinitionBlock ("","SSDT",2,"OP8MU ","OP8H4BUS",1)
{
 Scope (\_SB) {
  Device (BTQ0) {
   Name (_HID,"OPN0639")
   Name (_UID,One)
   Name (_DDN,"OnePlus 8 QCA6390 Bluetooth UART")
   Name (_CCA,Zero)
   Name (_CRS,ResourceTemplate() { Memory32Fixed(ReadWrite,0x00998000,0x4000) })
  }
 }
}
