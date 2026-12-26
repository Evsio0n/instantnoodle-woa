/* SPDX-License-Identifier: GPL-2.0-only */
/* Build HFI 6xx commands in caller-provided word arrays. Return the byte
   count stored in word zero. References are to Linux venus and iris. */
#include "hfi_pkt.h"

/* ---- system packets ---- */
/* struct hfi_sys_init_pkt {hdr, arch_type} (hfi_cmds.h:46-49), pkt_sys_init (hfi_cmds.c:14-19) */
uint32_t pkt_sys_init(uint32_t *p)
{
    p[0] = 12;
    p[1] = HFI_CMD_SYS_INIT;
    p[2] = HFI_VIDEO_ARCH_OX;
    return p[0];
}

/* struct hfi_sys_get_property_pkt {hdr, num_properties, data} (hfi_cmds.h:74-78), pkt_sys_image_version
   (hfi_cmds.c:154-160) */
uint32_t pkt_sys_get_property(uint32_t *p, uint32_t prop)
{
    p[0] = 16;
    p[1] = HFI_CMD_SYS_GET_PROPERTY;
    p[2] = 1;
    p[3] = prop;
    return p[0];
}

/* pkt_sys_debug_config (hfi_cmds.c:38-50): struct_size(pkt, data, 1) + struct hfi_debug_config {config, mode}
   (hfi_helper.h:632-635) = 16 + 8 */
uint32_t pkt_sys_debug_config(uint32_t *p, uint32_t mode, uint32_t config)
{
    p[0] = 24;
    p[1] = HFI_CMD_SYS_SET_PROPERTY;
    p[2] = 1;
    p[3] = HFI_PROPERTY_SYS_DEBUG_CONFIG;
    p[4] = config;
    p[5] = mode;
    return p[0];
}

/* pkt_sys_power_control (hfi_cmds.c:125-134): 16 + struct hfi_enable (hfi_helper.h:656-658) */
uint32_t pkt_sys_power_control(uint32_t *p, uint32_t enable)
{
    p[0] = 20;
    p[1] = HFI_CMD_SYS_SET_PROPERTY;
    p[2] = 1;
    p[3] = HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL;
    p[4] = enable;
    return p[0];
}

/* ---- session packets ---- */
/* struct hfi_session_init_pkt {shdr, session_domain, session_codec} (hfi_cmds.h:93-97), pkt_session_init
   (hfi_cmds.c:162-175); I iris_hfi_gen1_session_open (iris_hfi_gen1_command.c:92-131) */
uint32_t pkt_session_init(uint32_t *p, uint32_t sid, uint32_t domain, uint32_t codec)
{
    p[0] = 20;
    p[1] = HFI_CMD_SYS_SESSION_INIT;
    p[2] = sid;
    p[3] = domain;
    p[4] = codec;
    return p[0];
}

/* struct hfi_session_pkt {shdr} (hfi_helper.h:1298-1300), pkt_session_cmd (hfi_cmds.c:177-182): SESSION_END,
   LOAD_RESOURCES, START, STOP, RELEASE_RESOURCES, CONTINUE, ABORT */
uint32_t pkt_session_cmd(uint32_t *p, uint32_t type, uint32_t sid)
{
    p[0] = 12;
    p[1] = type;
    p[2] = sid;
    return p[0];
}

/* struct hfi_session_set_property_pkt {shdr, num_properties, data[]} (hfi_cmds.h:107-111): size =
   sizeof(*pkt) 16 + ptype 4 + payload (pkt_session_set_property_4xx/6xx, hfi_cmds.c:1189-1349) */
uint32_t pkt_session_set_property(uint32_t *p, uint32_t sid, uint32_t ptype, const uint32_t *payload, uint32_t words)
{
    p[0] = 20 + 4 * words;
    p[1] = HFI_CMD_SESSION_SET_PROPERTY;
    p[2] = sid;
    p[3] = 1;
    p[4] = ptype;
    for (uint32_t i = 0; i < words; ++i)
        p[5 + i] = payload[i];
    return p[0];
}

/* struct hfi_session_set_buffers_pkt {shdr, buffer_type, buffer_size, extradata_size, min_buffer_size,
   num_buffers, buffer_info[]} (hfi_cmds.h:113-121); internal buffers: one u32 address each,
   min_buffer_size = buffer_size, extradata_size 0 (pkt_session_set_buffers, hfi_cmds.c:184-221;
   I iris_hfi_gen1_queue_internal_buffer, iris_hfi_gen1_command.c:339-373) */
uint32_t pkt_session_set_buffers(uint32_t *p, uint32_t sid, uint32_t type, uint32_t size, uint32_t addr)
{
    p[0] = 36;
    p[1] = HFI_CMD_SESSION_SET_BUFFERS;
    p[2] = sid;
    p[3] = type;
    p[4] = size;
    p[5] = 0;
    p[6] = size;
    p[7] = 1;
    p[8] = addr;
    return p[0];
}

/* struct hfi_session_release_buffer_pkt {shdr, buffer_type, buffer_size, extradata_size, response_req,
   num_buffers, buffer_info[]} (hfi_cmds.h:223-231); size = struct_size_t(set_buffers_pkt, buffer_info, 1) = 36
   (pkt_session_unset_buffers, hfi_cmds.c:223-262; I iris_hfi_gen1_session_unset_buffers :394-451) */
uint32_t pkt_session_release_buffers(uint32_t *p, uint32_t sid, uint32_t type, uint32_t size, uint32_t addr,
                                     uint32_t response)
{
    p[0] = 36;
    p[1] = HFI_CMD_SESSION_RELEASE_BUFFERS;
    p[2] = sid;
    p[3] = type;
    p[4] = size;
    p[5] = 0;
    p[6] = response;
    p[7] = 1;
    p[8] = addr;
    return p[0];
}

/* struct hfi_session_empty_buffer_compressed_pkt {shdr, time_stamp_hi, time_stamp_lo, flags, mark_target,
   mark_data, offset, alloc_len, filled_len, input_tag, packet_buffer, extradata_buffer, data} (hfi_cmds.h:141-155)
   = 60 bytes; pkt_session_etb_decoder (hfi_cmds.c:264-285); I iris_hfi_gen1_queue_input_buffer (:274-314) */
uint32_t pkt_session_etb(uint32_t *p, uint32_t sid, uint32_t flags, uint32_t alloc, uint32_t filled, uint32_t tag,
                         uint32_t addr)
{
    p[0] = 60;
    p[1] = HFI_CMD_SESSION_EMPTY_BUFFER;
    p[2] = sid;
    p[3] = 0;
    p[4] = 0;
    p[5] = flags;
    p[6] = 0;
    p[7] = 0;
    p[8] = 0;
    p[9] = alloc;
    p[10] = filled;
    p[11] = tag;
    p[12] = addr;
    p[13] = 0;
    p[14] = 0;
    return p[0];
}

/* struct hfi_session_fill_buffer_pkt {shdr, stream_id, offset, alloc_len, filled_len, output_tag, packet_buffer,
   extradata_buffer, data} (hfi_cmds.h:192-202) = 44 bytes; stream_id 0 = OUTPUT, 1 = OUTPUT2
   (pkt_session_ftb, hfi_cmds.c:313-337; I iris_hfi_gen1_queue_output_buffer :316-337) */
uint32_t pkt_session_ftb(uint32_t *p, uint32_t sid, uint32_t stream, uint32_t alloc, uint32_t tag, uint32_t addr)
{
    p[0] = 44;
    p[1] = HFI_CMD_SESSION_FILL_BUFFER;
    p[2] = sid;
    p[3] = stream;
    p[4] = 0;
    p[5] = alloc;
    p[6] = 0;
    p[7] = tag;
    p[8] = addr;
    p[9] = 0;
    p[10] = 0;
    return p[0];
}

/* struct hfi_session_flush_pkt {shdr, flush_type} (hfi_cmds.h:204-207), pkt_session_flush (hfi_cmds.c:370-388) */
uint32_t pkt_session_flush(uint32_t *p, uint32_t sid, uint32_t type)
{
    p[0] = 16;
    p[1] = HFI_CMD_SESSION_FLUSH;
    p[2] = sid;
    p[3] = type;
    return p[0];
}
