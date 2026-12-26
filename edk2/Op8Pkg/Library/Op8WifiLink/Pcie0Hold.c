/* SPDX-License-Identifier: MIT */
/* Pcie0Hold.c -- PCIe0 and the QCA6390 Wi-Fi chip brought up and handed to Windows (pci.sys through ACPI PCI0 and MCFG).

   Op8HoldPcie0ForWindows (bs, st) is called by the board's boot manager after Bluetooth's hand-off and after OpenRadioVotes
   (RadioSupply.c); the register pages must be mapped. Steps:
     - rails through the firmware's RPMh protocol: smpa6 950, smpf2 950, smpa5 1900, smpc8 1350, ldoc5 1800, ldoa9 1200,
       ldoa5 880 mV; WLAN_EN (gpio20) high;
     - GCC PCIe0 power domain, clocks (aux 19.2 MHz, refgen 100 MHz), resets, PARF as root complex, the PHY sequence of the
       board's qcom,pcie@1c00000, PERST (gpio79) released, link trained at 5 GT/s x1;
     - root port class code 0x0604 and bus numbers 0/1/1 (as Linux dw_pcie_setup_rc);
     - iATU outbound region 0: configuration type 0 in CFG-shift mode over 0x60100000..0x601fffff (bus 1 = ECAM), region 1:
       memory 0x60300000..0x63ffffff identity-mapped (the PCI0 _CRS window).
   Then the SSDT with \_SB.PCI0 and, unless the platform already has one, an MCFG with segment 0 at 0x60000000, buses 0..1,
   are installed. On any failure everything is unwound and no table is installed; Windows then boots without Wi-Fi. Nothing
   touches MSI, BARs or the endpoint's command register.

   DMA. The apps SMMU (0x15000000) runs with SCR0.USFCFG = 1, so an unmatched stream faults. pcie0_stream() gives PCIe0 the
   stream group of the board's device tree: the PARF BDF-to-SID table as Linux qcom_pcie_config_sid_1_9_0 for iommu-map
   <0 0x1c00>, <0x100 0x1c01>, and one SMR 0x1c00 mask 0x7f in a free slot from the top, routed bypass. When the S2CR does not
   keep a bypass type (the firmware behaviour Linux qcom_smmu_cfg_probe detects as bypass_quirk), a context bank emulates
   bypass as Linux does: CBAR type S1-translate/S2-bypass, SCTLR.M = 0. The bank must be below 64: qcsmmu8250 keeps a table of
   64 banks. Its INF assigns banks 2 and 9..0x38 and the firmware uses 0..5, so the highest bank in 57..63 with CBAR at reset
   and no SMR routed to it is taken. Op8Pcie0Publish() writes the result to a debug marker.

   Coherency. ACPI says _CCA 1, so Windows skips cache maintenance, but a bank with SCTLR = 0 passes the PCIe master's own,
   non-coherent attributes through: the chip then reads stale memory and drops frames. The bank's bypass attributes
   therefore force Normal write-back, inner shareable: SCTLR MTCFG (bit 20) with MemAttr 0xF (bits 19:16) and SHCFG inner
   shareable (2 << 22); M stays 0. */
#include <Uefi.h>
#include <Protocol/AcpiTable.h>
#include <stdbool.h>
#include <stdint.h>
#include "Pcie0Aml.inc"   /* static const UINT8 Pcie0Aml[], the SSDT; make it with build.sh */

EFI_STATUS RadioVote(CONST CHAR8 *, UINT32, BOOLEAN);
EFI_STATUS RadioBcm(BOOLEAN);

static EFI_BOOT_SERVICES *bs;
static inline uint32_t ReadReg(UINTN a) { return *(volatile UINT32 *)a; }
static inline void WriteReg(UINTN a, UINT32 v) { *(volatile UINT32 *)a = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void sleep_us(UINT32 n) { bs->Stall(n); }
static UINTN PinRegister(unsigned n) { return 0x0f900000UL + 4096UL * n; }
static void SetPinFunction(unsigned n, unsigned f, unsigned pull, unsigned ma) { WriteReg(PinRegister(n), pull | (f << 2) | ((ma / 2 - 1) << 6)); }
static void SetPinOutput(unsigned n, bool high, unsigned pull, unsigned ma) { WriteReg(PinRegister(n) + 4, high ? 2 : 0); WriteReg(PinRegister(n), pull | ((ma / 2 - 1) << 6) | 0x200); }

#define GCC_PHYS                0x00100000ul
#define GCC_VOTE                0x52008
#define GCC_PCIE_0_BCR          0x6b000
#define GCC_PCIE_0_GDSCR        0x6b004
#define GCC_PCIE_0_SLV_Q2A_CBCR 0x6b010
#define GCC_PCIE_0_SLV_AXI_CBCR 0x6b014
#define GCC_PCIE_0_MSTR_AXI_CBCR 0x6b01c
#define GCC_PCIE_0_CFG_AHB_CBCR 0x6b024
#define GCC_PCIE_0_AUX_CBCR     0x6b028
#define GCC_PCIE_0_AUX_RCG      0x6b038
#define GCC_PCIE_0_PHY_BCR      0x6c01c
#define GCC_PCIE_REFGEN_RCG     0x6f014
#define GCC_PCIE0_REFGEN_CBCR   0x6f02c
#define GCC_PCIE_WIFI_CLKREF    0x8c004
#define GCC_DDRSS_PCIE_SF_TBU   0x8d058
#define GCC_AGGRE_NOC_PCIE_TBU  0x9000c
#define CBCR_OFF                (1u << 31)
#define GDSC_COLLAPSE           (1u << 0)
#define GDSC_ON                 (1u << 31)
#define RCG_UPDATE              (1u << 0)
#define VOTES_ALL               0x3fu

#define PARF_PHYS               0x01c00000ul
#define PHY_PHYS                0x01c06000ul
#define DBI_PHYS                0x60000000ul
#define IATU_PHYS               0x60001000ul   /* unrolled iATU: outbound region i at + i * 0x200 */
#define CONF_PHYS               0x60100000ul
#define MEM_PHYS                0x60300000ul
#define MEM_LIMIT               0x63fffffful
#define PARF_SYS_CTRL           0x000
#define PARF_PM_CTRL            0x020
#define PARF_PHY_CTRL           0x040
#define PARF_MHI_CLOCK_RESET_CTRL 0x174
#define PARF_AXI_MSTR_WR_ADDR_HALT 0x1a8
#define PARF_LTSSM              0x1b0
#define PARF_INT_ALL_MASK       0x22c
#define PARF_DBI_BASE_ADDR      0x350
#define PARF_SLV_ADDR_SPACE_SIZE 0x358
#define PARF_DEVICE_TYPE        0x1000
#define ELBI_SYS_STTS           0xf28
#define XMLH_LINK_UP            0x400
#define DBI_LINK_STATUS         0x080
#define DBI_DEVICE_CONTROL      0x078
#define DBI_LINK_CONTROL2       0x0a0
#define DBI_SPCIE_CAP           0x154
#define DBI_GEN2_CTRL           0x80c
#define DBI_GEN3_RELATED        0x890
#define DBI_MISC_CONTROL        0x8bc
#define IATU_CTRL1              0x00
#define IATU_CTRL2              0x04
#define IATU_LBAR               0x08
#define IATU_UBAR               0x0c
#define IATU_LAR                0x10
#define IATU_LTAR               0x14
#define IATU_UTAR               0x18
#define PHY_STATUS              0x814
#define PHY_POWER_DOWN          0x840
#define PIN_WLAN_EN 20
#define PIN_PERST 79
#define PIN_CLKREQ 80
#define PIN_WAKE 81

/* the PHY sequence of the board's qcom,pcie@1c00000 */
static const uint16_t phy_sequence[][2] = {
	{ 0x840, 0x03 }, { 0x094, 0x08 }, { 0x154, 0x34 }, { 0x16c, 0x08 }, { 0x058, 0x0f }, { 0x0a4, 0x42 }, { 0x110, 0x24 },
	{ 0x11c, 0x03 }, { 0x118, 0xb4 }, { 0x10c, 0x02 }, { 0x1bc, 0x11 }, { 0x0bc, 0x82 }, { 0x0d4, 0x03 }, { 0x0d0, 0x55 },
	{ 0x0cc, 0x55 }, { 0x0b0, 0x1a }, { 0x0ac, 0x0a }, { 0x0c4, 0x68 }, { 0x0e0, 0x02 }, { 0x0dc, 0xaa }, { 0x0d8, 0xab },
	{ 0x0b8, 0x34 }, { 0x0b4, 0x14 }, { 0x158, 0x01 }, { 0x074, 0x06 }, { 0x07c, 0x16 }, { 0x084, 0x36 }, { 0x078, 0x06 },
	{ 0x080, 0x16 }, { 0x088, 0x36 }, { 0x1b0, 0x1e }, { 0x1ac, 0xca }, { 0x1b8, 0x18 }, { 0x1b4, 0xa2 }, { 0x050, 0x07 },
	{ 0x010, 0x01 }, { 0x01c, 0x31 }, { 0x020, 0x01 }, { 0x024, 0xde }, { 0x028, 0x07 }, { 0x030, 0x4c }, { 0x034, 0x06 },
	{ 0x29c, 0x12 }, { 0x284, 0x35 }, { 0x23c, 0x11 }, { 0x51c, 0x03 }, { 0x518, 0x1c }, { 0x524, 0x1e }, { 0x4e8, 0x00 },
	{ 0x4ec, 0x0e }, { 0x4f0, 0x4a }, { 0x4f4, 0x0f }, { 0x5b4, 0x04 }, { 0x434, 0x7f }, { 0x444, 0x70 }, { 0x510, 0x17 },
	{ 0x4d4, 0x04 }, { 0x4d8, 0x07 }, { 0x598, 0xd4 }, { 0x59c, 0x54 }, { 0x5a0, 0xdb }, { 0x5a4, 0x3b }, { 0x5a8, 0x31 },
	{ 0x584, 0x24 }, { 0x588, 0xe4 }, { 0x58c, 0xec }, { 0x590, 0x3b }, { 0x594, 0x36 }, { 0x570, 0x3f }, { 0x574, 0x3f },
	{ 0x578, 0xff }, { 0x57c, 0x7f }, { 0x580, 0x14 }, { 0x4fc, 0x00 }, { 0x4f8, 0xc0 }, { 0x460, 0x30 }, { 0x464, 0x00 },
	{ 0x5bc, 0x0c }, { 0x4dc, 0x1b }, { 0x408, 0x0c }, { 0x414, 0x03 }, { 0x5b8, 0x30 }, { 0x9a4, 0x01 }, { 0xc90, 0x00 },
	{ 0xc40, 0x01 }, { 0xc48, 0x01 }, { 0xc50, 0x00 }, { 0xcb4, 0x33 }, { 0xcbc, 0x00 }, { 0xce0, 0x58 }, { 0xca4, 0x0f },
	{ 0x048, 0x90 }, { 0xc1c, 0xc1 }, { 0x988, 0x77 }, { 0x998, 0x0b }, { 0x8dc, 0x0d }, { 0x9ec, 0x12 }, { 0x800, 0x00 },
	{ 0x844, 0x03 },
};

static UINTN GccRegister(UINT32 offset) { return GCC_PHYS + offset; }
static void set_bits(UINTN a, UINT32 clear, UINT32 bits) { WriteReg(a, (ReadReg(a) & ~clear) | bits); (void)ReadReg(a); }
static bool clocked, domain_attempted;
static UINT32 clocks_before[5], gdsc_before;
static const uint32_t clock_restore_offsets[] = { GCC_VOTE, GCC_PCIE0_REFGEN_CBCR, GCC_PCIE_WIFI_CLKREF,
                                                  GCC_DDRSS_PCIE_SF_TBU, GCC_AGGRE_NOC_PCIE_TBU };

static bool branch_on(UINTN enable, uint32_t bit, uint32_t cbcr)
{
	set_bits(enable, 0, bit);
	for (unsigned us = 0; cbcr != 0 && (ReadReg(GccRegister(cbcr)) & CBCR_OFF); us += 10) {
		if (us > 2000)
			return false;
		sleep_us(10);
	}
	return true;
}
static bool rcg_set(uint32_t rcg, uint32_t source, uint32_t half_divider)
{
	uint32_t cfg = ReadReg(GccRegister(rcg + 4));
	if ((cfg & 0x71f) == (source << 8 | half_divider))
		return true;
	WriteReg(GccRegister(rcg + 4), (cfg & ~0x371fu) | source << 8 | half_divider);
	set_bits(GccRegister(rcg), 0, RCG_UPDATE);
	for (unsigned us = 0; ReadReg(GccRegister(rcg)) & RCG_UPDATE; us += 10) {
		if (us > 2000)
			return false;
		sleep_us(10);
	}
	return true;
}
static void reset_pulse(uint32_t bcr) { WriteReg(GccRegister(bcr), 1); sleep_us(1000); WriteReg(GccRegister(bcr), 0); sleep_us(1000); }
static void clocks_off(void)
{
	for (unsigned i = 0; i < sizeof(clock_restore_offsets) / sizeof(clock_restore_offsets[0]); i++) {
		uint32_t mask = i == 0 ? VOTES_ALL : 1;
		set_bits(GccRegister(clock_restore_offsets[i]), mask, clocks_before[i] & mask);
	}
	sleep_us(100);
	set_bits(GccRegister(GCC_PCIE_0_GDSCR), GDSC_COLLAPSE, gdsc_before & GDSC_COLLAPSE);
	clocked = domain_attempted = false;
	RadioBcm(FALSE);
}
static bool clocks_on(void)
{
	gdsc_before = ReadReg(GccRegister(GCC_PCIE_0_GDSCR));
	for (unsigned i = 0; i < sizeof(clock_restore_offsets) / sizeof(clock_restore_offsets[0]); i++)
		clocks_before[i] = ReadReg(GccRegister(clock_restore_offsets[i]));
	domain_attempted = true;
	if (EFI_ERROR(RadioBcm(TRUE)))
		return false;
	set_bits(GccRegister(GCC_PCIE_0_GDSCR), GDSC_COLLAPSE, 0);
	for (unsigned us = 0; !(ReadReg(GccRegister(GCC_PCIE_0_GDSCR)) & GDSC_ON); us += 10) {
		if (us > 5000)
			return false;
		sleep_us(10);
	}
	if (!rcg_set(GCC_PCIE_0_AUX_RCG, 0, 1) || !rcg_set(GCC_PCIE_REFGEN_RCG, 1, 11))
		return false;
	if (!branch_on(GccRegister(GCC_AGGRE_NOC_PCIE_TBU), 1, GCC_AGGRE_NOC_PCIE_TBU) ||
	    !branch_on(GccRegister(GCC_DDRSS_PCIE_SF_TBU), 1, GCC_DDRSS_PCIE_SF_TBU) ||
	    !branch_on(GccRegister(GCC_PCIE_WIFI_CLKREF), 1, GCC_PCIE_WIFI_CLKREF) ||
	    !branch_on(GccRegister(GCC_PCIE0_REFGEN_CBCR), 1, GCC_PCIE0_REFGEN_CBCR) ||
	    !branch_on(GccRegister(GCC_VOTE), 1u << 3, GCC_PCIE_0_AUX_CBCR) ||
	    !branch_on(GccRegister(GCC_VOTE), 1u << 2, GCC_PCIE_0_CFG_AHB_CBCR) ||
	    !branch_on(GccRegister(GCC_VOTE), 1u << 1, GCC_PCIE_0_MSTR_AXI_CBCR) ||
	    !branch_on(GccRegister(GCC_VOTE), 1u << 0, GCC_PCIE_0_SLV_AXI_CBCR) ||
	    !branch_on(GccRegister(GCC_VOTE), 1u << 5, GCC_PCIE_0_SLV_Q2A_CBCR))
		return false;
	reset_pulse(GCC_PCIE_0_BCR);
	reset_pulse(GCC_PCIE_0_PHY_BCR);
	clocked = true;
	return true;
}
static UINT32 link_status;
static bool link_train(void)
{
	uint32_t status = 0, link = 0;
	set_bits(DBI_PHYS + DBI_GEN2_CTRL, 0x1f00, 1u << 8);
	set_bits(DBI_PHYS + DBI_GEN3_RELATED, 1, 0);
	set_bits(DBI_PHYS + DBI_MISC_CONTROL, 0, 1);
	WriteReg(DBI_PHYS + DBI_SPCIE_CAP, 0x55555555);
	set_bits(DBI_PHYS + DBI_MISC_CONTROL, 1, 0);
	set_bits(DBI_PHYS + DBI_LINK_CONTROL2, 0xf, 2);
	set_bits(DBI_PHYS + DBI_DEVICE_CONTROL, 0x7000, 5u << 12);
	set_bits(PARF_PHYS + PARF_LTSSM, 0, 1u << 8);
	for (unsigned tries = 0; tries <= 20; tries++) {
		sleep_us(5000);
		status = ReadReg(DBI_PHYS + ELBI_SYS_STTS);
		link = ReadReg(DBI_PHYS + DBI_LINK_STATUS);
		if ((status & XMLH_LINK_UP) && (link & 1u << 29) && ReadReg(DBI_PHYS) != 0xffffffffu) {
			link_status = link;
			return true;
		}
	}
	link_status = link;
	return false;
}
static void iatu_region(unsigned region, UINT32 type, UINT32 base, UINT32 limit, UINT32 target, UINT32 enable)
{
	UINTN r = IATU_PHYS + region * 0x200u;
	WriteReg(r + IATU_CTRL2, 0);
	WriteReg(r + IATU_CTRL1, type);
	WriteReg(r + IATU_LBAR, base);
	WriteReg(r + IATU_UBAR, 0);
	WriteReg(r + IATU_LAR, limit);
	WriteReg(r + IATU_LTAR, target);
	WriteReg(r + IATU_UTAR, 0);
	WriteReg(r + IATU_CTRL2, enable);
}
static bool pcie_on(void)
{
	uint32_t ready = 0;
	SetPinOutput(PIN_PERST, false, 1, 2);
	SetPinFunction(PIN_CLKREQ, 1, 3, 2);
	SetPinFunction(PIN_WAKE, 0, 3, 2);
	sleep_us(1000);
	if (!clocks_on())
		return false;
	WriteReg(PARF_PHYS + PARF_DEVICE_TYPE, 0x4);
	set_bits(PARF_PHYS + PARF_PM_CTRL, 1u << 5, 0);
	set_bits(PARF_PHYS + PARF_PHY_CTRL, 1, 0);
	WriteReg(PARF_PHYS + PARF_DBI_BASE_ADDR, 0);
	WriteReg(PARF_PHYS + PARF_SYS_CTRL, 0x365e);
	set_bits(PARF_PHYS + PARF_MHI_CLOCK_RESET_CTRL, 0, 1u << 4);
	WriteReg(PARF_PHYS + PARF_INT_ALL_MASK, 0);
	WriteReg(PARF_PHYS + PARF_SLV_ADDR_SPACE_SIZE, 0x4000000);
	set_bits(PARF_PHYS + PARF_AXI_MSTR_WR_ADDR_HALT, 0, 1u << 31);
	for (unsigned i = 0; i < sizeof(phy_sequence) / sizeof(phy_sequence[0]); i++) {
		WriteReg(PHY_PHYS + phy_sequence[i][0], phy_sequence[i][1]);
		(void)ReadReg(PHY_PHYS + phy_sequence[i][0]);
	}
	sleep_us(1000);
	branch_on(GccRegister(GCC_VOTE), 1u << 4, 0);
	for (unsigned tries = 0; tries <= 10 && ((ready = ReadReg(PHY_PHYS + PHY_STATUS)) & 1u << 6); tries++)
		sleep_us(1000);
	if (ready & 1u << 6)
		return false;
	sleep_us(10000);
	SetPinOutput(PIN_PERST, true, 1, 2);
	sleep_us(1000);
	if (!link_train())
		return false;
	/* root port as a PCI-PCI bridge with bus numbers 0/1/1 (Linux dw_pcie_setup_rc) */
	set_bits(DBI_PHYS + DBI_MISC_CONTROL, 0, 1);
	WriteReg(DBI_PHYS + 0x08, (ReadReg(DBI_PHYS + 0x08) & 0xff) | 0x06040000u);
	set_bits(DBI_PHYS + DBI_MISC_CONTROL, 1, 0);
	WriteReg(DBI_PHYS + 0x18, (ReadReg(DBI_PHYS + 0x18) & 0xff000000u) | 0x00010100u);
	iatu_region(0, 0x4, (UINT32)CONF_PHYS, (UINT32)CONF_PHYS + 0xfffff, 0, (1u << 31) | (1u << 28));
	iatu_region(1, 0x0, (UINT32)MEM_PHYS, (UINT32)MEM_LIMIT, (UINT32)MEM_PHYS, 1u << 31);
	return ReadReg(CONF_PHYS) == 0x110117cbu;
}

static EFI_STATUS InstallTable(UINT8 *table, UINTN length)
{
	EFI_GUID id = EFI_ACPI_TABLE_PROTOCOL_GUID;
	EFI_ACPI_TABLE_PROTOCOL *tables = NULL;
	UINTN key = 0;
	EFI_STATUS s = bs->LocateProtocol(&id, NULL, (VOID **)&tables);
	return EFI_ERROR(s) ? s : tables->InstallAcpiTable(tables, table, length, &key);
}
static BOOLEAN guid_eq(CONST EFI_GUID *a, CONST EFI_GUID *b)
{
	CONST UINT8 *x = (CONST UINT8 *)a, *y = (CONST UINT8 *)b;
	for (UINTN i = 0; i < sizeof(EFI_GUID); i++)
		if (x[i] != y[i])
			return FALSE;
	return TRUE;
}
static BOOLEAN have_table(EFI_SYSTEM_TABLE *st, UINT32 signature)
{
	static CONST EFI_GUID acpi20 = {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
	for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
		EFI_CONFIGURATION_TABLE *c = &st->ConfigurationTable[i];
		if (!guid_eq(&c->VendorGuid, &acpi20))
			continue;
		UINT8 *rsdp = c->VendorTable;
		UINT64 xsdt = *(UINT64 *)(rsdp + 24);
		if (!xsdt)
			return FALSE;
		UINT32 length = *(UINT32 *)(UINTN)(xsdt + 4);
		for (UINT32 off = 36; off + 8 <= length; off += 8) {
			UINT64 entry = *(UINT64 *)(UINTN)(xsdt + off);
			if (entry && *(UINT32 *)(UINTN)entry == signature)
				return TRUE;
		}
	}
	return FALSE;
}

static UINT32 report[20];  /* 0 stage, 1 link status, 2 endpoint id, 3 subsystem, 4 SSDT status, 5 MCFG status, 6 MCFG present before,
                              7 unwind status, 8 SMMU stage, 9 SCR0, 10 IDR0, 11 IDR1, 12 slot | mode << 16 (| bank << 24), 13 S2CR,
                              14 SMR, 15 BDF table entry 0x15, 16 BDF_TO_SID_CFG before, 17 after, 18 bank CBAR after, 19 bank SCTLR */
CONST UINT32 *Op8Pcie0Report(VOID) { return report; }

#define SMMU_PHYS        0x15000000ul
#define SMMU_SMR         0x800u
#define SMMU_S2CR        0xc00u
#define PARF_BDF_TO_SID  0x2000u
#define PARF_BDF_TO_SID_CFG 0x2c00u   /* bit 0 bypasses the table (Linux sets it only in endpoint mode) */
#define PCIE0_SID        0x1c00u
#define PCIE0_SID_MASK   0x7fu
static BOOLEAN IsMapped(UINTN address)
{
	UINT64 el, par;
	__asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
	if (el == 4)
		__asm__ volatile("at s1e1r, %1; isb; mrs %0, par_el1" : "=r"(par) : "r"(address) : "memory");
	else if (el == 8)
		__asm__ volatile("at s1e2r, %1; isb; mrs %0, par_el1" : "=r"(par) : "r"(address) : "memory");
	else
		return FALSE;
	return !(par & 1) && (par & 0x0000fffffffff000ULL) == (address & ~4095UL);
}
static void pcie0_stream(void)
{
	/* PARF BDF-to-SID hash table (CRC-8, polynomial 0x07, of the big-endian BDF): BDF 0 hashes to 0 with an all-zero
	   entry (offset 0), BDF 0x100 to 0x15: BDF << 16 | (0x1c01 - 0x1c00) << 8 | next 0. */
	for (unsigned i = 0; i < 256; i++)
		WriteReg(PARF_PHYS + PARF_BDF_TO_SID + 4 * i, 0);
	WriteReg(PARF_PHYS + PARF_BDF_TO_SID + 4 * 0x15, 0x0100u << 16 | 1u << 8);
	report[15] = ReadReg(PARF_PHYS + PARF_BDF_TO_SID + 4 * 0x15);
	report[16] = ReadReg(PARF_PHYS + PARF_BDF_TO_SID_CFG);
	set_bits(PARF_PHYS + PARF_BDF_TO_SID_CFG, 1, 0);
	report[17] = ReadReg(PARF_PHYS + PARF_BDF_TO_SID_CFG);
	report[8] = 1;
	if (!IsMapped(SMMU_PHYS) || !IsMapped(SMMU_PHYS + 0x1000))
		return;
	UINT32 scr0 = ReadReg(SMMU_PHYS), idr0 = ReadReg(SMMU_PHYS + 0x20), idr1 = ReadReg(SMMU_PHYS + 0x24);
	report[9] = scr0; report[10] = idr0; report[11] = idr1;
	report[8] = 2;
	/* stream matching (IDR0.SMS), 15-bit SMRs (SCR0.EXIDENABLE clear), a plausible group/bank count */
	UINT32 groups = idr0 & 0xff, banks = idr1 & 0xff;
	/* QHEE shows 87 groups at EL1; the hardware reports 150 at EL2 (IDR0 0x7c017e96). The SMR and S2CR arrays are 256 words
	   each, so any 8-bit count fits. */
	if (idr0 == 0xffffffffu || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !groups || !banks)
		return;
	report[8] = 3;
	int slot = -1;
	for (int i = (int)groups - 1; i >= 0; i--) {
		UINT32 smr = ReadReg(SMMU_PHYS + SMMU_SMR + 4 * i);
		if (!(smr & 1u << 31)) {
			if (slot < 0)
				slot = i;
			continue;
		}
		UINT32 id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
		if (((id ^ PCIE0_SID) & ~(mask | PCIE0_SID_MASK) & 0x7fff) == 0) {   /* something already claims these streams */
			report[12] = (UINT32)i | 3u << 16;
			report[13] = ReadReg(SMMU_PHYS + SMMU_S2CR + 4 * i);
			report[14] = smr;
			report[8] = 4;
			return;
		}
	}
	if (slot < 0)
		return;
	UINTN s2cr = SMMU_PHYS + SMMU_S2CR + 4 * (UINTN)slot, smr = SMMU_PHYS + SMMU_SMR + 4 * (UINTN)slot;
	UINT32 mode = 1;
	/* At EL1 QHEE traps this write and does not keep a bypass S2CR, so the context bank below is used. At EL2 nothing traps
	   it: the bypass type would be kept, with the master's own non-coherent attributes, and qcsmmu8250 would import an SMR
	   whose S2CR names bank 0xff into its table of 64 banks. So at EL2 bypass is not tried and the stream goes to the same
	   bank, with the same coherent attributes. */
	UINT64 current_el;
	__asm__ volatile("mrs %0, CurrentEL" : "=r"(current_el));
	if (current_el != 8)
		WriteReg(s2cr, 1u << 16 | 0xff);                   /* TYPE bypass, CBNDX 0xff, PRIVCFG default */
	if (current_el == 8 || (ReadReg(s2cr) >> 16 & 3) != 1) {
		/* bypass not kept: emulate it with a free context bank in 57..63 (S1 translate / S2 bypass, SCTLR.M = 0) */
		UINTN page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
		UINT32 cb = 0;
		for (UINT32 c = (banks < 64 ? banks : 64) - 1; c >= 57 && !cb; c--) {
			/* QHEE shows an unused bank's CBAR as 0; the hardware at EL2 holds 0x00020000 there (S1 translate, S2 fault, VMID 0),
			   so at EL2 that value counts as unused too. */
			UINT32 cbar = ReadReg(SMMU_PHYS + page + 4 * c);
			if (cbar != 0 && !(current_el == 8 && cbar == 0x00020000u))   /* GR1 CBAR not at reset */
				continue;
			BOOLEAN routed = FALSE;
			for (UINT32 i = 0; i < groups && !routed; i++)
				routed = (ReadReg(SMMU_PHYS + SMMU_SMR + 4 * i) & 1u << 31) && (ReadReg(SMMU_PHYS + SMMU_S2CR + 4 * i) & 0x300ff) == c;
			if (!routed)
				cb = c;
		}
		UINTN cbregs = SMMU_PHYS + page * (2ul << (idr1 >> 28 & 7)) + page * cb;
		if (!cb || !IsMapped(cbregs)) {
			WriteReg(s2cr, 2u << 16 | 0xff);                   /* leave the slot as it was: fault, SMR invalid */
			return;
		}
		WriteReg(cbregs, 2u << 22 | 1u << 20 | 0xfu << 16);    /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
		/* GR1 CBAR: S1 translate, S2 bypass. At EL2 this is the hardware's own stage-2 bypass, whose attributes come from CBAR
		   (QHEE supplied them at EL1). MemAttr 0 there would be Device-nGnRnE, the strongest type, and wins when combined with
		   the SCTLR attributes above; so, as Linux arm_smmu_write_context_bank does for every stage-1 bank, the weakest types
		   are given (BPSHCFG non-shareable, MemAttr write-back) and the SCTLR attributes decide. */
		WriteReg(SMMU_PHYS + page + 4 * cb, current_el == 8 ? (1u << 16 | 0xfu << 12 | 3u << 8) : 1u << 16);
		WriteReg(s2cr, cb);                                    /* TYPE translate to that bank */
		mode = 2 | (current_el == 8 ? 4u : 0u) | cb << 8;   /* 4: chosen at EL2 without trying bypass */
		report[18] = ReadReg(SMMU_PHYS + page + 4 * cb);
		report[19] = ReadReg(cbregs);
	}
	WriteReg(smr, 1u << 31 | PCIE0_SID_MASK << 16 | PCIE0_SID);
	__asm__ volatile("dsb sy; isb" ::: "memory");
	report[12] = (UINT32)slot | mode << 16;
	report[13] = ReadReg(s2cr);
	report[14] = ReadReg(smr);
	report[8] = 5;
}
VOID Op8Pcie0Publish(UINT64 marker)
{
	if (!marker)
		return;
	volatile UINT32 *out = (volatile UINT32 *)(UINTN)(marker + 0x4f00);
	*(volatile UINT64 *)out = 0x554d4d5330494350ULL;   /* 'PCI0SMMU' */
	for (unsigned i = 0; i < 20; i++)
		out[2 + i] = report[i];
	for (UINTN off = 0; off < 0x80; off += 64)
		__asm__ volatile("dc cvac, %0" :: "r"((UINTN)out + off) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

EFI_STATUS Op8HoldPcie0ForWindows(EFI_BOOT_SERVICES *services, EFI_SYSTEM_TABLE *st)
{
	static CONST CHAR8 *rails[] = { "smpa6", "smpf2", "smpa5", "smpc8", "ldoc5", "ldoa9", "ldoa5" };
	static CONST UINT16 mv[] = { 950, 950, 1900, 1350, 1800, 1200, 880 };
	bs = services;
	EFI_STATUS s = EFI_DEVICE_ERROR;
	UINTN acquired = 0;
	report[0] = 1;
	for (; acquired < 7; acquired++) {
		s = RadioVote(rails[acquired], mv[acquired], TRUE);
		if (EFI_ERROR(s))
			goto unwind;
	}
	report[0] = 2;
	sleep_us(100000);
	SetPinOutput(PIN_WLAN_EN, true, 3, 16);
	sleep_us(1000);
	s = EFI_DEVICE_ERROR;
	if (!pcie_on())
		goto unwind;
	report[0] = 3;
	report[1] = link_status;
	report[2] = ReadReg(CONF_PHYS);
	report[3] = ReadReg(CONF_PHYS + 0x2c);
	pcie0_stream();
	s = InstallTable((UINT8 *)Pcie0Aml, sizeof(Pcie0Aml));
	report[4] = (UINT32)s;
	if (EFI_ERROR(s))
		goto unwind;
	report[6] = have_table(st, 0x4746434d);   /* 'MCFG' */
	if (!report[6]) {
		/* header ids as Qualcomm's SM8250 MTP MCFG (OEM "QCOM", table "QCOMEDK2", OEM revision 0x8180, creator "QCOM" 1),
		   in case Windows keys a platform ECAM behaviour on them; one allocation: segment 0, 0x60000000, buses 0..1 */
		static UINT8 mcfg[60] = { 'M', 'C', 'F', 'G', 60, 0, 0, 0, 1, 0, 'Q', 'C', 'O', 'M', ' ', ' ',
		                          'Q', 'C', 'O', 'M', 'E', 'D', 'K', '2', 0x80, 0x81, 0, 0, 'Q', 'C', 'O', 'M', 1, 0, 0, 0 };
		UINT8 *e = mcfg + 44;
		UINT64 base = DBI_PHYS;
		for (UINTN i = 0; i < 8; i++)
			e[i] = (UINT8)(base >> (8 * i));
		e[8] = 0; e[9] = 0;   /* segment 0 */
		e[10] = 0;            /* start bus */
		e[11] = 1;            /* end bus */
		UINT8 sum = 0;
		mcfg[9] = 0;
		for (UINTN i = 0; i < sizeof(mcfg); i++)
			sum += mcfg[i];
		mcfg[9] = (UINT8)(0 - sum);
		s = InstallTable(mcfg, sizeof(mcfg));
		report[5] = (UINT32)s;
	}
	report[0] = 4;
	return s;   /* tables installed (a failed MCFG install is reported but the link stays up) */
unwind:
	report[7] = (UINT32)s;
	if (acquired == 7) {
		SetPinOutput(PIN_PERST, false, 1, 2);
		if (clocked) {
			WriteReg(PHY_PHYS + PHY_POWER_DOWN, 0);
			set_bits(PARF_PHYS + PARF_PHY_CTRL, 0, 1);
		}
		if (domain_attempted)
			clocks_off();
		SetPinOutput(PIN_WLAN_EN, false, 1, 2);
	}
	/* smpa6/smpf2/smpa5/smpc8 stay: Bluetooth holds them. Only the PCIe-only rails go. */
	if (acquired >= 7)
		RadioVote("ldoa5", 880, FALSE);
	if (acquired >= 6)
		RadioVote("ldoa9", 1200, FALSE);
	if (acquired >= 5)
		RadioVote("ldoc5", 1800, FALSE);
	return s;
}
