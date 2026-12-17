/* 2026-12-13: Private provider
 * discovery only. A consumer must enumerate enabled instances and require
 * a single match. The SMMC and BCM query GUIDs are separate contracts. */
#pragma once
static const GUID Op8PrivateClass={
    0xc7dda6af,0xf449,0x4b19,{0x90,0x3e,0xce,0x97,0xb8,0xb7,0xab,0xc8}
};
