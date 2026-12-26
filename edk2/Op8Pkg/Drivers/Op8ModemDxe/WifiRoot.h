/* SPDX-License-Identifier: MIT */
// WifiRoot.h -- the Wi-Fi link's root port, as ClearHotPlug() changes it.
#pragma once

#define WIFI_ROOT     0x60000000u // the root port's own registers; Pcie0Hold.c has the link up and held when this runs
#define DBI_MISC      0x8bcu      // bit 0: the read-only registers can be written
#define PCI_CAPS      0x34u
#define PCIE_CAP_ID   0x10u
#define SLOT_CAPS     0x14u // from the PCI Express capability
#define SLOT_HOT_PLUG (1u << 6)
