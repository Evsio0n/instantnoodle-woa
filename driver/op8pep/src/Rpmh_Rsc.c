/* SPDX-License-Identifier: MIT */
/*
 * Sends votes through one TCS (trigger command set) of the application processor's RSC.
 *
 * A TCS holds up to 16 commands. Software fills them in, enables them and triggers the set; the hardware sends them to
 * the RPMh and sets the TCS's interrupt status when every command has been answered. op8pep polls that status instead
 * of taking the interrupt. The status is only recorded while the TCS's interrupt is enabled in the RSC, so it is
 * enabled here; Windows has no handler for the line and leaves it off in the interrupt controller.
 *
 * The status bits of the single commands are not enough to see the end: they keep the result of the previous transfer.
 *
 * Only the active TCS below is used. op8adsp and op8slpi send their start-up votes through TCS 2.
 */
#include "op8pep.h"
#include "Op8Rpmh.h"

/* DRV registers */
#define RSC_ID     0x000u
#define RSC_CONFIG 0x00cu /* commands per TCS 31:27, TCSs of DRV n at bit 6 * n */
/* TCS registers shared by all sets */
#define RSC_IRQ_ENABLE 0xd00u
#define RSC_IRQ_STATUS 0xd04u
#define RSC_IRQ_CLEAR  0xd08u
/* One TCS, version 2 layout (version 3 moved these and has 24-byte commands) */
#define RSC_TCS(t)    (0xd00u + 0x2a0u * (t))
#define TCS_WAIT      0x10u
#define TCS_CONTROL   0x14u
#define TCS_STATUS    0x18u /* bit 0 = idle */
#define TCS_ENABLE    0x1cu
#define TCS_CMD(n)    (0x30u + 20u * (n))
#define CMD_MSGID     0x0u
#define CMD_ADDR      0x4u
#define CMD_DATA      0x8u
#define CMD_STATUS    0xcu
#define TCS_AMC_MODE  0x00010000u
#define TCS_AMC_START 0x01000000u
#define MSGID_WRITE   0x00010108u /* write, response required, 8 bytes */
#define CMD_COMPLETE  0x00010000u

#define RSC_STEP_US  10u
#define RSC_LIMIT_US 100000u

static ULONG ReadRsc(OP8_RSC *r, ULONG off)
{
    return r->Read(r->Context, off);
}

static VOID WriteRsc(OP8_RSC *r, ULONG off, ULONG v)
{
    r->Write(r->Context, off, v);
}

/* Write and wait until the register shows the value, as Linux does for the control and enable registers. */
static BOOLEAN WrSync(OP8_RSC *r, ULONG off, ULONG v)
{
    ULONG i;
    WriteRsc(r, off, v);
    for (i = 0; i < 100; i++) {
        if (ReadRsc(r, off) == v)
            return TRUE;
        r->Wait(r->Context, 1);
    }
    return FALSE;
}

/* Reads only. The caller fills in the callbacks and AllowWrite. */
ULONG Op8RscInit(OP8_RSC *Rsc)
{
    Rsc->Broken = FALSE;
    Rsc->LastUs = 0;
    Rsc->Id = ReadRsc(Rsc, RSC_ID);
    Rsc->Config = ReadRsc(Rsc, RSC_CONFIG);
    Rsc->Tcs = Rsc->Config >> (6 * OP8_RSC_DRV) & 0x3fu;
    Rsc->Commands = Rsc->Config >> 27 & 0x1fu;
    if ((Rsc->Id >> 16 & 0xffu) != 2 || Rsc->Tcs < OP8_RSC_TCS_COUNT || Rsc->Commands < OP8_RSC_CMDS) {
        Rsc->Broken = TRUE;
        return OP8_RSC_WRONG_HW;
    }
    return OP8_RSC_OK;
}

/* Clear the trigger first, then the mode: the order the hardware asks for. */
static BOOLEAN RscUntrigger(OP8_RSC *r, ULONG control)
{
    ULONG v = ReadRsc(r, control) & ~TCS_AMC_START;
    return WrSync(r, control, v) && WrSync(r, control, v & ~TCS_AMC_MODE);
}

/* Sends the commands in order and waits until all have taken effect. One caller at a time. */
ULONG Op8RscSend(OP8_RSC *Rsc, const OP8_RPMH_CMD *Cmd, ULONG Count)
{
    const ULONG t = RSC_TCS(OP8_RSC_TCS_ACTIVE), bit = 1u << OP8_RSC_TCS_ACTIVE;
    ULONG i, j, us, mask;
    if (!Count || Count > OP8_RSC_CMDS)
        return OP8_RSC_BAD_REQUEST;
    for (i = 0; i < Count; i++)
        for (j = 0; j < i; j++)
            if (Cmd[i].Addr == Cmd[j].Addr) /* the hardware does not allow two requests for one resource at a time */
                return OP8_RSC_BAD_REQUEST;
    if (Rsc->Broken)
        return OP8_RSC_WRONG_HW;
    if (!Rsc->AllowWrite)
        return OP8_RSC_READ_ONLY;
    if (!(ReadRsc(Rsc, t + TCS_STATUS) & 1) || ReadRsc(Rsc, t + TCS_ENABLE))
        return OP8_RSC_BUSY;

    mask = (1u << Count) - 1;
    if (!RscUntrigger(Rsc, t + TCS_CONTROL))
        goto stuck;
    WriteRsc(Rsc, RSC_IRQ_CLEAR, bit);
    if (!(ReadRsc(Rsc, RSC_IRQ_ENABLE) & bit) && !WrSync(Rsc, RSC_IRQ_ENABLE, ReadRsc(Rsc, RSC_IRQ_ENABLE) | bit))
        goto stuck;
    if (ReadRsc(Rsc, RSC_IRQ_STATUS) & bit)
        goto stuck;
    for (i = 0; i < Count; i++) {
        WriteRsc(Rsc, t + TCS_CMD(i) + CMD_MSGID, MSGID_WRITE);
        WriteRsc(Rsc, t + TCS_CMD(i) + CMD_ADDR, Cmd[i].Addr);
        WriteRsc(Rsc, t + TCS_CMD(i) + CMD_DATA, Cmd[i].Data);
    }
    /* Each command waits for the one before it. */
    if (!WrSync(Rsc, t + TCS_WAIT, mask) || !WrSync(Rsc, t + TCS_ENABLE, mask) ||
        !WrSync(Rsc, t + TCS_CONTROL, TCS_AMC_MODE)) {
        /* Nothing was triggered; take the commands out again. */
        WrSync(Rsc, t + TCS_ENABLE, 0);
        goto stuck;
    }
    WriteRsc(Rsc, t + TCS_CONTROL, TCS_AMC_MODE | TCS_AMC_START);

    for (us = 0; !(ReadRsc(Rsc, RSC_IRQ_STATUS) & bit); us += RSC_STEP_US) {
        if (us >= RSC_LIMIT_US) {
            Rsc->Broken = TRUE; /* the set may still run: leave it alone */
            return OP8_RSC_TIMEOUT;
        }
        Rsc->Wait(Rsc->Context, RSC_STEP_US);
    }
    Rsc->LastUs = us;
    for (i = 0; i < Count; i++)
        if (!(ReadRsc(Rsc, t + TCS_CMD(i) + CMD_STATUS) & CMD_COMPLETE)) {
            Rsc->Broken = TRUE;
            return OP8_RSC_INCOMPLETE;
        }
    if (!RscUntrigger(Rsc, t + TCS_CONTROL) || !WrSync(Rsc, t + TCS_ENABLE, 0))
        Rsc->Broken = TRUE; /* this vote arrived; the next one could not be sent */
    WriteRsc(Rsc, RSC_IRQ_CLEAR, bit);
    return OP8_RSC_OK;
stuck:
    Rsc->Broken = TRUE;
    return OP8_RSC_STUCK;
}

VOID Op8RscSnapshot(OP8_RSC *Rsc, ULONG Tcs, ULONG *Out)
{
    const ULONG t = RSC_TCS(Tcs);
    ULONG i;
    Out[0] = ReadRsc(Rsc, t + TCS_WAIT);
    Out[1] = ReadRsc(Rsc, t + TCS_CONTROL);
    Out[2] = ReadRsc(Rsc, t + TCS_STATUS);
    Out[3] = ReadRsc(Rsc, t + TCS_ENABLE);
    for (i = 0; i < OP8_RSC_CMDS; i++) {
        Out[4 + 3 * i] = ReadRsc(Rsc, t + TCS_CMD(i) + CMD_ADDR);
        Out[5 + 3 * i] = ReadRsc(Rsc, t + TCS_CMD(i) + CMD_DATA);
        Out[6 + 3 * i] = ReadRsc(Rsc, t + TCS_CMD(i) + CMD_STATUS);
    }
}
