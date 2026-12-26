/* SPDX-License-Identifier: MIT */
/*
 * op8bind.h -- How a KMDF driver names the class extensions it uses.
 *
 * The class extensions' stub libraries (NetAdapterCxStub.lib, mbbcxstub.lib) are not needed: the record a stub library would add is written out in the drivers' own files (op8net.c, op8mbb.c).
 * Its layout is WDF's WDF_CLASS_BIND_INFO, 0x50 bytes. The KMDF stub (FxStubBindClasses, before DriverEntry) walks the
 * section ".kmdfclassbind" from its start marker in "$a" to its end marker in "$c", skips empty slots, and binds each
 * record it finds (the loop advances by the record's Size, so two records work). "$b" puts a record between the markers; the section is read and write like theirs, so the
 * linker sorts the three together.
 */
#pragma once

typedef struct {
    ULONG Size;
    PCWSTR ClassName;
    ULONG Major, Minor, Build;
    PVOID FunctionTable;       /* filled by the class extension */
    ULONG FunctionTableCount;
    PVOID ClassBindInfo;       /* where the class extension stores its globals for this driver */
    PVOID ClientBindClass, ClientUnbindClass, ClassModule;
} OP8_CLASS_BIND;
C_ASSERT(sizeof(OP8_CLASS_BIND) == 0x50);
#pragma section(".kmdfclassbind$b", read, write)
