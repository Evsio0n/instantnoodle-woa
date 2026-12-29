//  Load both SSDTs into a separate ACPICA namespace.
DefinitionBlock("","DSDT",2,"OP8MU ","KPTEST  ",1) {
 Scope(\_SB) {
  Device(SPMI) { Name(_HID,"OPN0FEE") }
  Device(BMON) { Name(_HID,"OPN0FEF") Name(CALL,Zero) Method(POLL,0){Increment(CALL)} }
 }
}
