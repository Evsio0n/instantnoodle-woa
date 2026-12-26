#!/bin/sh
# SPDX-License-Identifier: MIT
# build.sh MU_SILICIUM OUT -- the modem link driver (Op8ModemDxe.efi, op8modem.ffs) and the objects of the Wi-Fi link
# (Library/Op8WifiLink) that the board's boot manager links in. Needs clang, lld-link, iasl, python3 and Project Mu's
# BaseTools (GenFw, GenSec, GenFfs) on the PATH or in MU_SILICIUM.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 /path/to/Mu-Silicium /path/to/output" >&2; exit 2; }
here=$(CDPATH= cd "$(dirname "$0")" && pwd); wifi="$here/../../Library/Op8WifiLink"
mkdir -p "$2"; mu=$(CDPATH= cd "$1" && pwd); out=$(CDPATH= cd "$2" && pwd)
command -v GenFw > /dev/null || for d in "$mu"/Mu_Basecore/BaseTools/Bin/Mu-Basetools_extdep/*; do
  if "$d/GenFw" --version > /dev/null 2>&1; then PATH="$d:$PATH"; break; fi    # the folder made for this computer
done
h="$mu/Mu_Basecore/MdePkg/Include"
cc() {
  clang --target=aarch64-unknown-windows-msvc -ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check -fshort-wchar \
    -mgeneral-regs-only -mno-unaligned-access -Os -Wall -Werror -Wno-unused-function -I. -I"$out" -I"$h" -I"$h/AArch64" \
    -I"$mu/Mu_Basecore/MdeModulePkg/Include" "$@"
}
cd "$here"
iasl -p "$out/Pcie2" Pcie2.asl > "$out/iasl.log"
iasl -p "$out/Pcie0" "$here/../../../InstantnoodlePkg/Acpi/Pcie0Resources.asl" >> "$out/iasl.log"
python3 - "$out" <<'PY'
import re, sys, uuid
from pathlib import Path
out = Path(sys.argv[1])
rows = re.search(r'modemRoot\[\]=\{([^}]*)\}', Path('Pcie2Tables.inc').read_text())[1]
if bytes(int(x, 16) for x in rows.split(',') if x.strip()) != (out / 'Pcie2.aml').read_bytes():
    sys.exit('Pcie2.asl does not give the modemRoot of Pcie2Tables.inc (other iasl version?)')
aml = (out / 'Pcie0.aml').read_bytes()
(out / 'Pcie0Aml.inc').write_text('static const UINT8 Pcie0Aml[%d] = { %s };\n' % (len(aml), ', '.join('0x%02x' % b for b in aml)))
# DEPEX: PUSH gEfiAcpiTableProtocolGuid, PUSH gEfiAcpiSdtProtocolGuid, AND, END
ids = ['ffe06bdd-6107-46a6-7bb2-5a9c7ec5275c', 'eb97088e-cfdf-49c6-be4b-d906a5b20e86']
(out / 'depex.bin').write_bytes(b''.join(b'\x02' + uuid.UUID(g).bytes_le for g in ids) + b'\x03\x08')
PY
for f in Op8ModemDxe Pcie2Windows ModemReset MapModem Mem; do cc -c "$f.c" -o "$out/$f.obj"; done
cc -DOP8_RPMH_CLIENT='"op8_mdm"' -c "$wifi/RadioSupply.c" -o "$out/RadioSupply.obj"
for f in Pcie0Hold RadioSupply; do cc -c "$wifi/$f.c" -o "$out/Wifi$f.obj"; done
cd "$out"
lld-link /timestamp:0 /nodefaultlib /entry:Entry /dll /driver /subsystem:efi_boot_service_driver /machine:arm64 /base:0 \
  /align:4096 /merge:.rdata=.data /opt:ref /map:Op8ModemDxe.map /out:Op8ModemDxe.dll \
  Op8ModemDxe.obj Pcie2Windows.obj ModemReset.obj RadioSupply.obj MapModem.obj Mem.obj
GenFw -e DXE_DRIVER -o Op8ModemDxe.efi Op8ModemDxe.dll
GenSec -s EFI_SECTION_DXE_DEPEX -o m.dpx depex.bin
GenSec -s EFI_SECTION_PE32 -o m.pe32 Op8ModemDxe.efi
GenSec -s EFI_SECTION_USER_INTERFACE -n Op8ModemDxe -o m.ui
GenFfs -t EFI_FV_FILETYPE_DRIVER -g 6F3A1D52-8C0E-4B7B-9D1C-2E5570C4A1B6 -o op8modem.ffs -i m.dpx -i m.pe32 -i m.ui
