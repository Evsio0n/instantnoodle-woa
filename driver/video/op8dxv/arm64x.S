/* SPDX-License-Identifier: MIT */
/* What the Microsoft C runtime normally adds to an ARM64X image (we link no CRT).
   ARM64X = one DLL with an ARM64 half for native programs and an ARM64EC half for emulated x64 programs. The Qualcomm D3D11 driver we stand in
   for is one, so ours has to be one too: an x64 program cannot load a plain ARM64 DLL and would lose D3D11.
   Assembled twice: for ARM64EC (load configuration + CHPE metadata + call helpers) and for ARM64 (load configuration only; lld copies the CHPE pointer).
   Layout: winnt.h IMAGE_LOAD_CONFIG_DIRECTORY64, ntimage.h IMAGE_ARM64EC_METADATA. The symbols with no definition here are made by lld. */
        .section .rdata,"dr"
        .globl  _load_config_used
        .p2align 3, 0
_load_config_used:
        .word   0x140                           /* Size */
        .fill   0xC4, 1, 0
#ifdef __arm64ec__
        .xword  __chpe_metadata                 /* 0xC8 CHPEMetadataPointer */
#else
        .xword  0
#endif
        .fill   0x140 - 0xD0, 1, 0
#ifdef __arm64ec__
        .globl  __chpe_metadata
        .p2align 3, 0
__chpe_metadata:
        .word   1                               /* Version */
        .rva    __hybrid_code_map
        .word   __hybrid_code_map_count
        .rva    __x64_code_ranges_to_entry_points
        .rva    __arm64x_redirection_metadata
        .rva    __os_arm64x_dispatch_call_no_redirect
        .rva    __os_arm64x_dispatch_ret
        .rva    __os_arm64x_check_call
        .rva    __os_arm64x_check_icall
        .rva    __os_arm64x_check_icall_cfg
        .rva    __arm64x_native_entrypoint      /* AlternateEntryPoint */
        .rva    __hybrid_auxiliary_iat
        .word   __x64_code_ranges_to_entry_points_count
        .word   __arm64x_redirection_metadata_count
        .rva    __os_arm64x_get_x64_information
        .rva    __os_arm64x_set_x64_information
        .rva    __arm64x_extra_rfe_table
        .word   __arm64x_extra_rfe_table_size
        .rva    __os_arm64x_dispatch_fptr
        .rva    __hybrid_auxiliary_iat_copy
        .fill   0x20, 1, 0

        .section .00cfg,"dr"                    /* filled in by the loader before any code of the image runs */
        .p2align 12, 0
        .macro  slot name
        .globl  \name
\name:  .xword  0
        .endm
        slot    __os_arm64x_dispatch_call_no_redirect
        slot    __os_arm64x_dispatch_ret
        slot    __os_arm64x_check_call
        slot    __os_arm64x_check_icall
        slot    __os_arm64x_check_icall_cfg
        slot    __os_arm64x_get_x64_information
        slot    __os_arm64x_set_x64_information
        slot    __os_arm64x_dispatch_fptr

        .section .text,"xr",discard,__icall_helper_arm64ec
        .globl  __icall_helper_arm64ec          /* lld's import thunks jump here: x11 = target, x10 = exit thunk */
        .p2align 2, 0
        .seh_proc __icall_helper_arm64ec
__icall_helper_arm64ec:
        stp     x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        mov     x29, sp
        .seh_set_fp
        .seh_endprologue
        adrp    x16, __os_arm64x_check_icall
        ldr     x16, [x16, :lo12:__os_arm64x_check_icall]
        blr     x16
        .seh_startepilogue
        ldp     x29, x30, [sp], #16
        .seh_save_fplr_x 16
        .seh_endepilogue
        br      x11
        .seh_endproc
#endif
