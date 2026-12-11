## @file
#  Op8Pkg for instantnoodle.dsc only (重構計畫, 2026-12-11).
#  The FDF side: Op8El2Dxe is listed in instantnoodlePkg Include/APRIORI.inc
#  right after Pcd.inf and in instantnoodle.fdf [FV.FvMain].
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

[LibraryClasses.common]
  Op8Lib|Op8Pkg/Library/Op8Lib/Op8Lib.inf
  # The SEC libraries (Op8SecLib, Op8SecHookLib) are mapped in instantnoodle.dsc
  # [LibraryClasses], next to the device's other overrides (2026-12-11).

[Components.common]
  Op8Pkg/Drivers/Op8El2Dxe/Op8El2Dxe.inf
