/* SPDX-License-Identifier: MIT */
// Op8ModemDxe.c -- brings up PCIe2 (the Snapdragon X55 modem) and hands it to Windows as PCI segment 2.
//
// Order.  The driver only registers an ACPI notification (EFI_ACPI_SDT_PROTOCOL).  The board's boot manager brings the Wi-Fi
// link up (Library/Op8WifiLink/Pcie0Hold.c) and installs the SSDT whose OEM Table ID is "OP8PCIE0"; the ACPI driver calls
// back right after that, and the modem is brought up inside that call.  Both links use votes on ldoa5, ldoa9 and SN12, and
// the Rpmh driver keeps one vote per resource, not per client.  When Wi-Fi fails, Pcie0Hold.c takes those votes away; a modem
// brought up before it would lose its supplies while Windows still sees its root port.  So: no Wi-Fi, no modem, no O2MD table.
//
// MCFG.  Pcie0Hold.c installs its one-segment MCFG only if there is none.  This driver's table for segments 0 and 2 is then
// already there, but only when the modem's link is up and checked.  On any failure the driver installs nothing but its record,
// the link is stopped, and the Wi-Fi step publishes its own MCFG.
//
// DMA.  The modem cannot master the bus here: PCI_COMMAND.BME is checked to be 0, and its streams (0x1D00, 0x1D01) have no
// SMMU entry until Op8El2Dxe's HostRoutes.inc writes them at ExitBootServices.
//
// Record.  ACPI table 'O2MD' (36-byte header, 32 words), published once the Wi-Fi SSDT was seen.  Words 0..14 and 16..28 are
// described in Pcie2Windows.c, and: [0] 0x70 a page in [15] is not mapped, 0x71 no Rpmh votes (status in [29]); [15] that page;
// [29] OpenRadioVotes status; [30] time taken in ms; [31] CurrentEL in bits 15:0, and in bits 31:16 the low half of the Wi-Fi
// root port's Slot Capabilities as they were found (ClearHotPlug; 0: not read).
//
// ClearHotPlug().  The controller's reset value says that the Wi-Fi chip's slot supports hot-plug, so Windows lists the chip as
// a device that can be taken out.  It is soldered to the board.  Linux clears the same bit on Qualcomm's controllers
// (drivers/pci/controller/dwc/pcie-qcom.c, qcom_pcie_clear_hpc()).
#include <Uefi.h>
#include <Protocol/AcpiSystemDescriptionTable.h>

EFI_STATUS OpenRadioVotes(EFI_BOOT_SERVICES *);
EFI_STATUS InstallModemRoot(EFI_BOOT_SERVICES *, EFI_SYSTEM_TABLE *);
VOID PublishModemHandoff(EFI_BOOT_SERVICES *);
BOOLEAN ModemPageMapped(UINTN);
extern UINT32 modemState[32];

// every register page the link code touches that this driver does not map itself
static CONST UINT32 pages[] = {
  0x00106000, 0x0011f000, 0x00152000, 0x0016f000, 0x0018c000, 0x0018d000, 0x00190000,               // GCC
  0x0f501000, 0x0f503000, 0x0f538000, 0x0f539000, 0x0f555000, 0x0f556000, 0x0f557000,               // TLMM 1 3 56 57 85 86 87
  0x0c440000, 0x0c40a000, 0x0c600000, 0x0e600000,                                                   // SPMI arbiter
  0x15000000                                                                                        // APPS SMMU GR0
};

static EFI_SYSTEM_TABLE *system;
static BOOLEAN started;

static UINT64 ReadCounter(VOID) { UINT64 v; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v)); return v; }

#define WIFI_ROOT       0x60000000u   // the root port's own registers; Pcie0Hold.c has the link up and held when this runs
#define DBI_MISC        0x8bcu        // bit 0: the read-only registers can be written
#define PCI_CAPS        0x34u
#define PCIE_CAP_ID     0x10u
#define SLOT_CAPS       0x14u         // from the PCI Express capability
#define SLOT_HOT_PLUG   (1u << 6)

static UINT32 ClearHotPlug(VOID) {
  UINT32 cap, id, slot = 0;

  if (!ModemPageMapped(WIFI_ROOT)) {
    return 0;
  }
  cap = *(volatile UINT32 *)(UINTN)(WIFI_ROOT + PCI_CAPS) & 0xfcu;
  for (UINTN i = 0; i < 16 && cap >= 0x40u; i++) {
    id = *(volatile UINT32 *)(UINTN)(WIFI_ROOT + cap);
    if ((id & 0xffu) == PCIE_CAP_ID) {
      volatile UINT32 *misc = (volatile UINT32 *)(UINTN)(WIFI_ROOT + DBI_MISC);
      volatile UINT32 *caps = (volatile UINT32 *)(UINTN)(WIFI_ROOT + cap + SLOT_CAPS);

      slot = *caps;
      if (slot & SLOT_HOT_PLUG) {
        UINT32 old = *misc;
        *misc = old | 1u;
        *caps = slot & ~SLOT_HOT_PLUG;
        *misc = old;
        (VOID)*caps;                  // read back: the writes have arrived
      }
      break;
    }
    cap = id >> 8 & 0xfcu;
  }
  return slot & 0xffffu;
}

static VOID StartModem(VOID) {
  EFI_BOOT_SERVICES *bs = system->BootServices;
  UINT64 hz, el, start = ReadCounter();
  EFI_STATUS s = EFI_SUCCESS;
  UINT32 slot = ClearHotPlug();

  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
  __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
  for (UINTN i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
    if (!ModemPageMapped(pages[i])) {
      modemState[0] = 0x70;
      modemState[15] = pages[i];
      s = EFI_NO_MAPPING;
      break;
    }
  }
  if (!EFI_ERROR(s)) {
    s = OpenRadioVotes(bs);
    modemState[29] = (UINT32)s;
    if (EFI_ERROR(s)) {
      modemState[0] = 0x71;
    } else {
      s = InstallModemRoot(bs, system);
    }
  }
  modemState[1] = (UINT32)s;
  modemState[30] = hz ? (UINT32)((ReadCounter() - start) * 1000 / hz) : 0;
  modemState[31] = (UINT32)el | slot << 16;
  PublishModemHandoff(bs);
}

// Called by the ACPI driver after every table it installs, the ones of StartModem included (started is set first).  Never
// unregistered from here: the ACPI driver is walking its list of notifications.
static EFI_STATUS EFIAPI TableInstalled(IN EFI_ACPI_SDT_HEADER *table, IN EFI_ACPI_TABLE_VERSION version, IN UINTN key) {
  static CONST CHAR8 wifi[8] = { 'O', 'P', '8', 'P', 'C', 'I', 'E', '0' };

  (VOID)version;
  (VOID)key;
  if (started || !table || table->Signature != SIGNATURE_32('S', 'S', 'D', 'T')) {
    return EFI_SUCCESS;
  }
  for (UINTN i = 0; i < sizeof(wifi); i++) {
    if (table->OemTableId[i] != wifi[i]) {
      return EFI_SUCCESS;
    }
  }
  started = TRUE;
  StartModem();
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI Entry(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
  EFI_GUID id = EFI_ACPI_SDT_PROTOCOL_GUID;
  EFI_ACPI_SDT_PROTOCOL *sdt = NULL;
  EFI_STATUS s;

  (VOID)image;
  system = st;
  s = st->BootServices->LocateProtocol(&id, NULL, (VOID **)&sdt);   // in the DEPEX
  return EFI_ERROR(s) ? s : sdt->RegisterNotify(TRUE, TableInstalled);
}
