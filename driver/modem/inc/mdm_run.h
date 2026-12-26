/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_run.h -- the sequence: boot loader, images, mission, then the work */
#pragma once
#include "mdm.h"

/* Stages, in order; the result says the last one reached. */
enum {
    MDM_STAGE_NONE,
    MDM_STAGE_FILES,     /* modem_a mounted, sbl1.mbn read */
    MDM_STAGE_MHI,       /* memory for the rings */
    MDM_STAGE_SBL,       /* boot loader taken through BHI, SBL's Sahara channels started */
    MDM_STAGE_IMAGES,    /* Sahara: all images handed over */
    MDM_STAGE_MISSION,   /* the modem in EE AMSS on the same link */
    MDM_STAGE_CHANNELS,  /* mission channels started */
    MDM_STAGE_QRTR,      /* a QRTR datagram from the modem */
    MDM_STAGE_DMS_FOUND, /* DMS (service 2) announced */
    MDM_STAGE_DMS,       /* DMS answered */
    MDM_STAGE_RADIO,     /* the radio on: DMS reports online (0) */
    MDM_STAGE_SIM,       /* UIM answered: the card state of each slot */
    MDM_STAGE_NAS,       /* NAS answered: registration state */
    MDM_STAGE_HELD,      /* still up, online, at the end of the watch */
};

struct mdm_result {
    uint32_t version; /* 7  */
    uint32_t stage;
    int32_t error; /* errno of the step that stopped, 0 */
    uint32_t sbl_bytes, sbl_sum;
    uint32_t ee_sbl, images, bytes_lo, bytes_hi, unknown_id, read_errors;
    uint32_t mission_ms; /* from the boot loader's hand-over */
    uint32_t loopback;   /* echoes */
    uint32_t qrtr_in, qrtr_out, hellos, servers, resumes;
    uint32_t dms_node, dms_port;
    uint32_t mode_before, mode_after; /* DMS operating mode before and after the online request, 0xff unknown */
    uint32_t online_result,
        online_error; /* 0 accepted, 1 refused (online_error), 2 not sent (already online), ~0 no answer */
    uint32_t efs_syncs;
    uint32_t ee_end, mhistatus_end, link_down, held_s;
    uint32_t queue_drops, sys_errors, qrtr_lookups, qrtr_dropped;
    uint32_t ee_start, mhistatus_start;
    uint32_t mode_settled, online_tries;      /* mode_settled: not read any more, stays 0xff (the layout is kept) */
    uint32_t off_result, off_error, mode_end; /* the radio off (low power) when stopped: as online_result */
    uint32_t uim_result, uim_error,
        uim_slots; /* uim_result as online_result; card state 0 absent, 1 present, 2 error */
    uint32_t card_state[2], card_error[2], card_apps[2];
    uint32_t nas_result, nas_error, nas_polls, registration, cs_attach, ps_attach, radio_count, radio_first;
    uint32_t registered_polls, searching_polls; /* polls that read 1 (registered) and 2 (searching) */
    uint32_t signal_result, signal_error, signal_radio;
    int32_t signal_dbm;
    uint32_t tftp_reads, tftp_writes, tftp_missing, tftp_refused, tftp_done, tftp_client_errors, tftp_announced;
    uint32_t tftp_bytes_out, tftp_bytes_in;
    uint32_t sim_known, sim_slot, app_type, app_state, perso_state, pin1_state, gw_bound, sim_polls;
    uint32_t provision_tries, provision_result, provision_error; /* provision_result as online_result; 2 not needed */
    uint32_t ready_ms, registered_ms; /* from the radio on to the USIM ready and bound, and to registered; 0 never */
    uint32_t off_wait_ms;             /* how long the mode took to read low power after the request */
    /* each *_result as online_result (0 accepted, 1 refused with *_error, ~0 no answer or not asked) */
    uint32_t format_result, format_error, data_iface;
    uint32_t bind_result, bind_error, family_result, family_error;
    uint32_t start_result, start_error, start_tries, end_reason, end_type, end_verbose;
    uint32_t settings_result, settings_error, address_kind, dns_servers, mtu;
    uint32_t data_to_modem, data_from_modem, data_dropped, data_commands, data_other_mux, data_ms;
    uint32_t stop_result, stop_error;
    /* Windows' side. Counts, states and lengths only: no identifier is ever put here. */
    uint32_t net_adapter; /* the driver's own: 0 made and started, else the NTSTATUS; ~0 Windows asked for none yet */
    uint32_t net_link, net_from_host, net_not_ip4, net_dropped;
    uint32_t net_tx_queues, net_rx_queues, net_tx_lost, net_rx_lost, net_adapters, net_asked; /* the driver's own */
    uint32_t mbb_in, mbb_fetched, mbb_refused, mbb_lost, mbb_empty; /* the driver's own message queues */
    uint32_t ready_wait_ms; /* the driver's own: how long D0Entry waited for the start; ~0 it gave up */
    uint32_t mbim_in, mbim_out, mbim_opens, mbim_closes, mbim_commands, mbim_indications, mbim_errors;
    uint32_t mbim_unsupported, mbim_last_cid, mbim_last_status, mbim_cids; /* mbim_cids: bit n, command n was asked */
    uint32_t mbim_open, mbim_events;
    uint32_t radio_sets, radio_on, connects, disconnects, activation, nw_error;
    uint32_t apn_given, apn_chars, user_given; /* of Windows' last connect: whether it named an access point */
    /* each *_result as online_result; the lengths of what was read, never the text */
    uint32_t id_result, id_error, device_id_digits;
    uint32_t iccid_result, iccid_error, iccid_digits, imsi_result, imsi_error, imsi_digits;
    uint32_t home_result, home_error, home_id_digits, home_name_chars;
    uint32_t serving_id_digits, serving_name_chars, roaming;
    uint32_t profile_result, profile_error, profile_apn_chars;
    uint32_t rates_result, rates_error, rate_up_kbps, rate_down_kbps;
    uint32_t ready_state, register_state, packet_state, data_class, rssi_code; /* as Windows is told them */
    uint32_t session_result, session_error, session_lost;
    char revision[96], model[48], manufacturer[48];
};

/*
 * The whole start, then service (EFS saves, QRTR) until p->stopping(); after `watch_s` seconds of that the stage is
 * HELD.
 * Returns after hk_mhi_power_down(): the caller still turns bus mastering off before it frees the memory.
 */
void mdm_run(struct mdm_result *r, const struct mdm_platform *p, const struct hk_mhi_ops *ops, void *mhi_ctx,
             uint32_t watch_s);
/* When the modem was not started, or after mdm_run() returned on a failed start: Windows' MBIM messages are answered
   until p->stopping() (OPEN is refused), so nothing of Windows waits for a modem that is not there. */
void mdm_idle(struct mdm_result *r, const struct mdm_platform *p);
/* The hk_mhi_ops.receive and .status of the driver hand on to these (called on mdm_run's thread, from the MHI host). */
void mdm_receive(unsigned channel, const void *data, size_t length);
void mdm_status(enum hk_mhi_status what);
