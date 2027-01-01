#ifndef VELLUM_PROTOCOL_H
#define VELLUM_PROTOCOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VELLUM_PROTOCOL_MAGIC 0x564C4C4DU /* "VLLM" */
#define VELLUM_PROTOCOL_VERSION 1U
#define VELLUM_MAX_PLANES 4U
#define VELLUM_MAX_CONNECTOR_NAME 32U
#define VELLUM_MAX_PAYLOAD_BYTES 4096U
#define VELLUM_DEFAULT_FALLBACK_THRESHOLD 3U
#define VELLUM_DEFAULT_FENCE_TIMEOUT_MS 500U

typedef enum VellumMsgType {
    VELLUM_MSG_HELLO = 1,
    VELLUM_MSG_HELLO_ACK = 2,
    VELLUM_MSG_ALLOC_POOL = 3,
    VELLUM_MSG_SET_POLICY = 4,
    VELLUM_MSG_FRAME_READY = 5,
    VELLUM_MSG_RELEASE_SLOT = 6,
    VELLUM_MSG_FALLBACK_SHM = 7,
    VELLUM_MSG_ERROR_RESET = 8,
    VELLUM_MSG_CLI_STATUS_REQ = 9,
    VELLUM_MSG_CLI_STATUS_RESP = 10,
    VELLUM_MSG_CLI_CMD_REQ = 11,
    VELLUM_MSG_CLI_CMD_RESP = 12
} VellumMsgType;

typedef enum VellumClientRole {
    VELLUM_ROLE_EXTENSION = 1,
    VELLUM_ROLE_CLI = 2
} VellumClientRole;

typedef enum VellumTransportMode {
    VELLUM_TRANSPORT_DMABUF = 1,
    VELLUM_TRANSPORT_SHM = 2
} VellumTransportMode;

typedef enum VellumScalingMode {
    VELLUM_SCALE_COVER = 1,
    VELLUM_SCALE_CONTAIN = 2,
    VELLUM_SCALE_STRETCH = 3,
    VELLUM_SCALE_PANORAMIC = 4
} VellumScalingMode;

typedef enum VellumCliCmd {
    VELLUM_CLI_PAUSE = 1,
    VELLUM_CLI_RESUME = 2,
    VELLUM_CLI_RELOAD = 3
} VellumCliCmd;

typedef struct VellumMsgHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t seq;
    uint32_t payload_len;
} VellumMsgHeader;

typedef struct VellumHelloPayload {
    uint32_t role; /* VellumClientRole */
    uint32_t capabilities;
} VellumHelloPayload;

typedef struct VellumAllocPoolPayload {
    char connector[VELLUM_MAX_CONNECTOR_NAME];
    uint32_t generation;
    uint32_t slot_count;
    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    uint32_t transport_mode; /* VellumTransportMode */
    uint64_t shm_slot_stride;
    uint64_t shm_total_size;
} VellumAllocPoolPayload;

typedef struct VellumSetPolicyPayload {
    char connector[VELLUM_MAX_CONNECTOR_NAME];
    uint32_t paused;       /* 0 = running, 1 = paused */
    uint32_t fps_cap;      /* 0 = uncapped / media native */
    uint32_t scaling_mode; /* VellumScalingMode */
    uint32_t reason_flags; /* bitmask: fullscreen/lock/dpms/suspend/user */
} VellumSetPolicyPayload;

typedef struct VellumSlotDesc {
    char connector[VELLUM_MAX_CONNECTOR_NAME];
    uint32_t slot_id;
    uint32_t generation;
    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    uint32_t plane_count; /* 1 for normalized XRGB8888/ARGB8888 */
    uint64_t modifier;
    uint32_t offsets[VELLUM_MAX_PLANES];
    uint32_t strides[VELLUM_MAX_PLANES];
    uint64_t shm_offset;
    uint64_t pts_ns;
    uint32_t dmabuf_fd_count; /* SCM_RIGHTS fds preceding sync_fd */
    uint32_t has_sync_fd;     /* 1 if final SCM_RIGHTS fd is acquire sync_fd */
} VellumSlotDesc;

typedef struct VellumReleaseSlotPayload {
    char connector[VELLUM_MAX_CONNECTOR_NAME];
    uint32_t slot_id;
    uint32_t generation;
    uint32_t has_release_fence_fd; /* 1 if SCM_RIGHTS carries release_fence_fd */
} VellumReleaseSlotPayload;

typedef struct VellumFallbackShmPayload {
    char connector[VELLUM_MAX_CONNECTOR_NAME];
    uint32_t generation;
    uint32_t consecutive_failures;
    int32_t last_error_code;
} VellumFallbackShmPayload;

typedef struct VellumCliCmdPayload {
    uint32_t cmd; /* VellumCliCmd */
} VellumCliCmdPayload;

typedef struct VellumCliCmdRespPayload {
    int32_t status_code; /* 0 = OK, negative = -errno */
} VellumCliCmdRespPayload;

typedef struct VellumStatusPayload {
    uint32_t paused;
    uint32_t transport_mode; /* VellumTransportMode */
    uint32_t generation;
    uint32_t open_fds;
    uint64_t dropped_frames;
    uint64_t rss_kb;
    char decoder_backend[32];
    uint64_t frames_rendered;
    uint64_t uptime_sec;
    uint64_t shm_pool_kb;
    uint32_t actual_fps_x100;
    uint32_t target_fps_x100;
    uint32_t avg_decode_us;
    uint32_t max_decode_us;
    uint32_t cpu_percent_x100;
    uint32_t thread_count;
    uint32_t active_streams;
    uint32_t extension_connected;
    uint32_t width;
    uint32_t height;
} VellumStatusPayload;

#ifdef __cplusplus
}
#endif

#endif /* VELLUM_PROTOCOL_H */
