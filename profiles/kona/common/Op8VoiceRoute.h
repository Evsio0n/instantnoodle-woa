/* SPDX-License-Identifier: MIT
 *  Only the live modem gate can query this
 * fixed set of board routes. No caller-supplied addresses or SIDs. */
#pragma once
typedef struct {
    ULONG64 modem,apps;
    ULONG slot[3],bank[3];
} OP8_VOICE_ROUTE;
typedef struct {
    INTERFACE header;
    NTSTATUS (*read)(PVOID,ULONG64,OP8_VOICE_ROUTE *);
} OP8_VOICE_PATH;
static const GUID Op8VoicePathGuid={0x25dacbc7,0x57b9,0x49ce,{0xaf,0xa4,0x4d,0x04,0xe1,0x25,0x3d,0x77}};
