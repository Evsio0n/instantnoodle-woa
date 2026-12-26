/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* HFI 6xx packets for IRIS2, one builder per packet. Every layout is cited to Linux 7.3.1
   drivers/media/platform/qcom/venus (V = venus/, I = iris/). All packets are little-endian u32 arrays; the
   first word is the byte size, the second the packet type; session packets carry session_id in word 2
   (struct hfi_pkt_hdr / hfi_session_hdr_pkt, V hfi_helper.h:1288-1300). */
#include <stdint.h>

/* ---- command ids: V hfi_cmds.h:10-43 ---- */
#define HFI_CMD_SYS_INIT                  0x10001u
#define HFI_CMD_SYS_SET_PROPERTY          0x10005u
#define HFI_CMD_SYS_GET_PROPERTY          0x10006u
#define HFI_CMD_SYS_SESSION_INIT          0x10007u
#define HFI_CMD_SYS_SESSION_END           0x10008u
#define HFI_CMD_SESSION_SET_PROPERTY      0x11001u
#define HFI_CMD_SESSION_SET_BUFFERS       0x11002u
#define HFI_CMD_SYS_SESSION_ABORT         0x210001u
#define HFI_CMD_SESSION_LOAD_RESOURCES    0x211001u
#define HFI_CMD_SESSION_START             0x211002u
#define HFI_CMD_SESSION_STOP              0x211003u
#define HFI_CMD_SESSION_EMPTY_BUFFER      0x211004u
#define HFI_CMD_SESSION_FILL_BUFFER       0x211005u
#define HFI_CMD_SESSION_FLUSH             0x211008u
#define HFI_CMD_SESSION_RELEASE_BUFFERS   0x21100bu
#define HFI_CMD_SESSION_RELEASE_RESOURCES 0x21100cu
#define HFI_CMD_SESSION_CONTINUE          0x21100du

/* ---- message ids: V hfi_msgs.h:10-37 ---- */
#define HFI_MSG_SYS_INIT                  0x20001u
#define HFI_MSG_SYS_DEBUG                 0x20004u
#define HFI_MSG_SYS_SESSION_INIT          0x20006u
#define HFI_MSG_SYS_SESSION_END           0x20007u
#define HFI_MSG_SYS_PROPERTY_INFO         0x2000au
#define HFI_MSG_EVENT_NOTIFY              0x21001u
#define HFI_MSG_SYS_SESSION_ABORT         0x220004u
#define HFI_MSG_SESSION_LOAD_RESOURCES    0x221001u
#define HFI_MSG_SESSION_START             0x221002u
#define HFI_MSG_SESSION_STOP              0x221003u
#define HFI_MSG_SESSION_FLUSH             0x221006u
#define HFI_MSG_SESSION_EMPTY_BUFFER      0x221007u
#define HFI_MSG_SESSION_FILL_BUFFER       0x221008u
#define HFI_MSG_SESSION_PROPERTY_INFO     0x221009u
#define HFI_MSG_SESSION_RELEASE_RESOURCES 0x22100au
#define HFI_MSG_SESSION_RELEASE_BUFFERS   0x22100cu

/* ---- constants: V hfi_helper.h ---- */
#define HFI_ERR_NONE                                                  0u          /* :25 */
#define HFI_EVENT_SYS_ERROR                                           0x1u        /* :56 */
#define HFI_EVENT_SESSION_ERROR                                       0x2u        /* :57 */
#define HFI_EVENT_DATA_SEQ_SUFFICIENT                                 0x1000001u  /* :59 */
#define HFI_EVENT_DATA_SEQ_INSUFFICIENT                               0x1000002u  /* :60 */
#define HFI_EVENT_SESSION_SEQUENCE_CHANGED                            0x1000003u  /* :61 */
#define HFI_EVENT_RELEASE_BUFFER_REFERENCE                            0x1000006u  /* :64 */
#define HFI_BUFFERFLAG_EOS                                            0x1u        /* :66 */
#define HFI_BUFFERFLAG_DATACORRUPT                                    0x8u        /* :69 */
#define HFI_BUFFERFLAG_READONLY                                       0x200u      /* :75 */
#define HFI_BUFFERFLAG_DROP_FRAME                                     0x20000000u /* :80 */
#define HFI_FLUSH_ALL                                                 0x1000004u  /* :92 */
#define HFI_INDEX_EXTRADATA_INPUT_CROP                                0x0700000eu /* :114 */
#define HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL                        0x201001u   /* :129 */
#define HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO 0x201002u   /* :130 */
#define HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL                         0x20100cu   /* :140 */
#define HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS                       0x202001u   /* :147 */
#define HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS                            0x120300eu  /* :170 */
#define HFI_PROPERTY_CONFIG_VDEC_ENTROPY                              0x1204004u  /* :190 */
#define HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER                          0x1203005u  /* :160 */
#define HFI_OUTPUT_ORDER_DECODE                                       0x1000002u  /* :228 */
#define HFI_VIDEO_CODEC_H264                                          0x2u        /* :237 */
#define HFI_VIDEO_CODEC_HEVC                                          0x2000u     /* :247 */
#define HFI_VIDEO_CODEC_VP9                                           0x4000u     /* :248 */
#define HFI_BUFFER_INPUT                                              0x1u        /* :393-404 */
#define HFI_BUFFER_OUTPUT                                             0x2u
#define HFI_BUFFER_OUTPUT2                                            0x3u
#define HFI_BUFFER_INTERNAL_PERSIST                                   0x4u
#define HFI_BUFFER_INTERNAL_PERSIST_1                                 0x5u
#define HFI_BUFFER_INTERNAL_SCRATCH                                   0x6u /* v4/v6 values */
#define HFI_BUFFER_INTERNAL_SCRATCH_1                                 0x7u
#define HFI_BUFFER_INTERNAL_SCRATCH_2                                 0x8u
#define HFI_PROPERTY_SYS_DEBUG_CONFIG                                 0x1u       /* :423 */
#define HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL                       0x5u       /* :427 */
#define HFI_PROPERTY_SYS_IMAGE_VERSION                                0x6u       /* :428 */
#define HFI_PROPERTY_PARAM_FRAME_SIZE                                 0x1001u    /* :436 */
#define HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT                 0x1003u    /* :438 */
#define HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT                      0x1005u    /* :440 */
#define HFI_PROPERTY_PARAM_WORK_MODE                                  0x1015u    /* :452 */
#define HFI_PROPERTY_PARAM_WORK_ROUTE                                 0x1017u    /* :453 */
#define HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE                          0x2002u    /* :460 */
#define HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM                          0x1003001u /* :466 */
#define HFI_PROPERTY_PARAM_VDEC_CONCEAL_COLOR                         0x1003002u /* :467 */
#define HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH                        0x1003007u /* :469 */
#define HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT                            0x1003009u /* :470 */
#define HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE                          0x100300au /* :471 */
#define HFI_DEBUG_MSG_HIGH                                            0x04u      /* :622-627 */
#define HFI_DEBUG_MSG_ERROR                                           0x08u
#define HFI_DEBUG_MSG_FATAL                                           0x10u
#define HFI_DEBUG_MODE_QUEUE                                          0x01u   /* :629 */
#define HFI_COLOR_FORMAT_NV12                                         0x02u   /* :968 */
#define HFI_COLOR_FORMAT_NV12_UBWC                                    0x8002u /* :983-988 */
#define VIDC_CORE_ID_1                                                1u      /* :903 (iris HFI_CORE_ID_1) */
#define VIDC_WORK_MODE_1                                              1u      /* :911 */
#define VIDC_WORK_MODE_2                                              2u      /* venus core.h / helpers.c:1157 */
#define VIDC_SESSION_TYPE_DEC                                         2u /* V hfi.h:15, I iris_hfi_gen1_defines.h:14 */
#define HFI_VIDEO_ARCH_OX                                             1u

uint32_t pkt_sys_init(uint32_t *p);
uint32_t pkt_sys_get_property(uint32_t *p, uint32_t prop);
uint32_t pkt_sys_debug_config(uint32_t *p, uint32_t mode, uint32_t config);
uint32_t pkt_sys_power_control(uint32_t *p, uint32_t enable);
uint32_t pkt_session_init(uint32_t *p, uint32_t sid, uint32_t domain, uint32_t codec);
uint32_t pkt_session_cmd(uint32_t *p, uint32_t type, uint32_t sid);
uint32_t pkt_session_set_property(uint32_t *p, uint32_t sid, uint32_t ptype, const uint32_t *payload, uint32_t words);
uint32_t pkt_session_set_buffers(uint32_t *p, uint32_t sid, uint32_t type, uint32_t size, uint32_t addr);
uint32_t pkt_session_release_buffers(uint32_t *p, uint32_t sid, uint32_t type, uint32_t size, uint32_t addr,
                                     uint32_t response);
uint32_t pkt_session_etb(uint32_t *p, uint32_t sid, uint32_t flags, uint32_t alloc, uint32_t filled, uint32_t tag,
                         uint32_t addr);
uint32_t pkt_session_ftb(uint32_t *p, uint32_t sid, uint32_t stream, uint32_t alloc, uint32_t tag, uint32_t addr);
uint32_t pkt_session_flush(uint32_t *p, uint32_t sid, uint32_t type);

/* ---- message word offsets (V hfi_msgs.h) ---- */
/* session messages: shdr = words 0..2; error_type at word 3 for SESSION_INIT/END/LOAD/START/STOP/RELEASE_RES
   done (:80-90, 120-133, 241-244); FLUSH done {error_type, flush_type} (:145-149); RELEASE_BUFFERS done
   {error_type, num_buffers, buffer_info[]} (:246-251); EBD {error_type, offset, filled_len, input_tag,
   packet_buffer, extradata_buffer} (:151-160); event {event_id, event_data1, event_data2, ext[]} (:48-54);
   session PROPERTY_INFO {num_properties, property, data[]} (:234-239); sys PROPERTY_INFO {hdr, num_properties,
   property, data[]} (:113-118); SYS_DEBUG {hdr, msg_type, msg_size, ts_hi, ts_lo, msg_data[]} (:253-260). */
enum {
    FBD_STREAM_ID = 3,
    FBD_VIEW_ID,
    FBD_ERROR,
    FBD_TS_HI,
    FBD_TS_LO,
    FBD_FLAGS,
    FBD_MARK_TARGET,
    FBD_MARK_DATA,
    FBD_STATS,
    FBD_ALLOC_LEN,
    FBD_FILLED_LEN,
    FBD_OFFSET,
    FBD_FRAME_WIDTH,
    FBD_FRAME_HEIGHT,
    FBD_START_X,
    FBD_START_Y,
    FBD_INPUT_TAG,
    FBD_INPUT_TAG2,
    FBD_OUTPUT_TAG,
    FBD_PICTURE_TYPE,
    FBD_PACKET_BUFFER,
    FBD_EXTRADATA_BUFFER,
    FBD_WORDS /* struct hfi_msg_session_fbd_uncompressed_plane0_pkt, :182-207 */
};

_Static_assert(FBD_WORDS == 25, "fbd plane0 words");

enum { EBD_ERROR = 3, EBD_OFFSET, EBD_FILLED_LEN, EBD_INPUT_TAG, EBD_PACKET_BUFFER, EBD_WORDS = 9 };
