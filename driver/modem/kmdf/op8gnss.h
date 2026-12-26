/* SPDX-License-Identifier: MIT */
/*
 * op8gnss.h -- the modem's satellite receiver as Windows' location service wants one (the GNSS driver interface,
 * shared\gnssdriver.h, version 6).
 * The device is a child of the modem's that needs no driver of its own (a raw PDO, as in Microsoft's kbfiltr sample),
 * because NDIS answers the opens of the modem's own device object. Only the system and administrators may open it.
 */
#pragma once

struct op8gnss;

struct op8gnss_refused {
    ULONG code;
    NTSTATUS status;
    ULONG in, out;
}; /* a request of Windows' this receiver refused */

/* Makes the child; without it the modem works as before. Freed with Op8GnssFree once the modem's device object goes. */
NTSTATUS Op8GnssCreate(WDFDEVICE modem, PKEVENT wake, struct op8gnss **out);
void Op8GnssFree(struct op8gnss *g);
/* The modem's thread: how often a place is wanted (ms, 0 not at all), and a report with one. */
ULONG Op8GnssWant(struct op8gnss *g);
void Op8GnssTell(struct op8gnss *g, const struct mdm_fix *f);
/* The last request refused, once each: for the log. */
BOOLEAN Op8GnssRefused(struct op8gnss *g, struct op8gnss_refused *out);
