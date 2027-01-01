#define HAVE_EGL 1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <drm_fourcc.h>

#include "vellum_bridge.h"

#include <errno.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <poll.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "vellum/protocol.h"

#define VELLUM_MAX_RECV_FDS 8

enum {
    SIGNAL_FRAME_READY,
    SIGNAL_DISCONNECTED,
    LAST_SIGNAL
};

static guint signals[LAST_SIGNAL] = {0};

struct _VellumBridge {
    GObject parent_instance;

    CoglContext* cogl_ctx;
    EGLDisplay egl_display;

    PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR;
    PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR;
    PFNEGLCREATESYNCKHRPROC eglCreateSyncKHR;
    PFNEGLDESTROYSYNCKHRPROC eglDestroySyncKHR;
    PFNEGLWAITSYNCKHRPROC eglWaitSyncKHR;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC eglDupNativeFenceFDANDROID;

    int sock_fd;
    guint sock_source_id;
    uint32_t next_seq;

    void* shm_ptr;
    size_t shm_size;
    uint32_t shm_generation;

    uint32_t fallback_threshold;
    uint32_t consecutive_dmabuf_failures;
    uint32_t failure_generation;
    gboolean shm_latched;
};

G_DEFINE_TYPE(VellumBridge, vellum_bridge, G_TYPE_OBJECT)

static void close_fd_array(int* fds, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (fds[i] >= 0) {
            close(fds[i]);
            fds[i] = -1;
        }
    }
}

static void vellum_bridge_unmap_shm(VellumBridge* self) {
    if (self->shm_ptr != NULL && self->shm_ptr != MAP_FAILED) {
        munmap(self->shm_ptr, self->shm_size);
    }
    self->shm_ptr = NULL;
    self->shm_size = 0;
    self->shm_generation = 0;
}

static void resolve_egl_procs(VellumBridge* self) {
    if (self->cogl_ctx == NULL) {
        return;
    }
    self->egl_display = cogl_context_get_egl_display(self->cogl_ctx);
    if (self->egl_display == EGL_NO_DISPLAY) {
        return;
    }
    self->eglCreateImageKHR =
        (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    self->eglDestroyImageKHR =
        (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    self->eglCreateSyncKHR =
        (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    self->eglDestroySyncKHR =
        (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    self->eglWaitSyncKHR =
        (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    self->eglDupNativeFenceFDANDROID =
        (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
}

static gboolean drm_format_to_cogl(uint32_t drm_format, CoglPixelFormat* out_fmt) {
    switch (drm_format) {
        case DRM_FORMAT_XRGB8888:
            *out_fmt = COGL_PIXEL_FORMAT_BGRX_8888;
            return TRUE;
        case DRM_FORMAT_ARGB8888:
            *out_fmt = COGL_PIXEL_FORMAT_BGRA_8888_PRE;
            return TRUE;
        case DRM_FORMAT_XBGR8888:
            *out_fmt = COGL_PIXEL_FORMAT_RGBX_8888;
            return TRUE;
        case DRM_FORMAT_ABGR8888:
            *out_fmt = COGL_PIXEL_FORMAT_RGBA_8888_PRE;
            return TRUE;
        default:
            return FALSE;
    }
}

static gboolean send_packet_with_fds(VellumBridge* self,
                                     VellumMsgType type,
                                     const void* payload,
                                     uint32_t payload_len,
                                     const int* fds,
                                     size_t fd_count,
                                     GError** error) {
    if (self->sock_fd < 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_CONNECTED, "not connected to vellumd");
        return FALSE;
    }

    VellumMsgHeader hdr = {
        .magic = VELLUM_PROTOCOL_MAGIC,
        .version = VELLUM_PROTOCOL_VERSION,
        .type = (uint16_t)type,
        .seq = self->next_seq++,
        .payload_len = payload_len,
    };

    struct iovec iov[2];
    iov[0].iov_base = &hdr;
    iov[0].iov_len = sizeof(hdr);
    size_t iov_count = 1;
    if (payload != NULL && payload_len > 0) {
        iov[1].iov_base = (void*)payload;
        iov[1].iov_len = payload_len;
        iov_count = 2;
    }

    struct msghdr msg = {0};
    msg.msg_iov = iov;
    msg.msg_iovlen = iov_count;

    union {
        char buf[CMSG_SPACE(sizeof(int) * VELLUM_MAX_RECV_FDS)];
        struct cmsghdr align;
    } cmsg_u;
    memset(&cmsg_u, 0, sizeof(cmsg_u));

    if (fds != NULL && fd_count > 0 && fd_count <= VELLUM_MAX_RECV_FDS) {
        msg.msg_control = cmsg_u.buf;
        msg.msg_controllen = CMSG_SPACE(sizeof(int) * fd_count);
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fd_count);
        memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * fd_count);
    }

    if (sendmsg(self->sock_fd, &msg, MSG_NOSIGNAL) < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "sendmsg failed: %s", g_strerror(errno));
        return FALSE;
    }
    return TRUE;
}

static gboolean recv_packet_with_fds(int sock_fd,
                                     VellumMsgHeader* out_hdr,
                                     uint8_t* out_payload,
                                     size_t max_payload,
                                     int* out_fds,
                                     size_t* out_fd_count) {
    uint8_t buf[sizeof(VellumMsgHeader) + VELLUM_MAX_PAYLOAD_BYTES];
    struct iovec iov = {
        .iov_base = buf,
        .iov_len = sizeof(buf),
    };

    union {
        char buf[CMSG_SPACE(sizeof(int) * VELLUM_MAX_RECV_FDS)];
        struct cmsghdr align;
    } cmsg_u;
    memset(&cmsg_u, 0, sizeof(cmsg_u));

    struct msghdr msg = {0};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_u.buf;
    msg.msg_controllen = sizeof(cmsg_u.buf);

    *out_fd_count = 0;
    ssize_t n = recvmsg(sock_fd, &msg, MSG_CMSG_CLOEXEC);
    if (n < (ssize_t)sizeof(VellumMsgHeader)) {
        return FALSE;
    }

    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
            size_t count = bytes / sizeof(int);
            const int* raw = (const int*)CMSG_DATA(cmsg);
            for (size_t i = 0; i < count; ++i) {
                if (*out_fd_count < VELLUM_MAX_RECV_FDS) {
                    out_fds[(*out_fd_count)++] = raw[i];
                } else {
                    close(raw[i]);
                }
            }
        }
    }

    memcpy(out_hdr, buf, sizeof(VellumMsgHeader));
    if (out_hdr->magic != VELLUM_PROTOCOL_MAGIC ||
        out_hdr->version != VELLUM_PROTOCOL_VERSION ||
        out_hdr->payload_len > max_payload ||
        (size_t)n != sizeof(VellumMsgHeader) + out_hdr->payload_len) {
        close_fd_array(out_fds, *out_fd_count);
        *out_fd_count = 0;
        return FALSE;
    }

    if (out_hdr->payload_len > 0) {
        memcpy(out_payload, buf + sizeof(VellumMsgHeader), out_hdr->payload_len);
    }
    return TRUE;
}

/* Consumes sync_fd (either transferred to EGL or closed). */
static void wait_acquire_sync(VellumBridge* self, int sync_fd) {
    if (sync_fd < 0) {
        return;
    }

    if (self->egl_display != EGL_NO_DISPLAY &&
        self->eglCreateSyncKHR != NULL &&
        self->eglWaitSyncKHR != NULL &&
        self->eglDestroySyncKHR != NULL) {
        EGLint attribs[] = {
            EGL_SYNC_NATIVE_FENCE_FD_ANDROID, sync_fd,
            EGL_NONE
        };
        EGLSyncKHR sync = self->eglCreateSyncKHR(
            self->egl_display, EGL_SYNC_NATIVE_FENCE_ANDROID, attribs);
        if (sync != EGL_NO_SYNC_KHR) {
            /* EGL takes ownership of sync_fd on success. */
            self->eglWaitSyncKHR(self->egl_display, sync, 0);
            self->eglDestroySyncKHR(self->egl_display, sync);
            return;
        }
    }

    struct pollfd pfd = { .fd = sync_fd, .events = POLLIN, .revents = 0 };
    poll(&pfd, 1, 16);
    close(sync_fd);
}

static int export_release_fence(VellumBridge* self) {
    if (self->egl_display == EGL_NO_DISPLAY ||
        self->eglCreateSyncKHR == NULL ||
        self->eglDestroySyncKHR == NULL ||
        self->eglDupNativeFenceFDANDROID == NULL) {
        return -1;
    }

    EGLSyncKHR sync = self->eglCreateSyncKHR(
        self->egl_display, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    if (sync == EGL_NO_SYNC_KHR) {
        return -1;
    }

    glFlush();
    int fence_fd = self->eglDupNativeFenceFDANDROID(self->egl_display, sync);
    self->eglDestroySyncKHR(self->egl_display, sync);
    if (fence_fd == EGL_NO_NATIVE_FENCE_FD_ANDROID) {
        return -1;
    }
    return fence_fd;
}

static CoglTexture* import_dmabuf_texture(VellumBridge* self,
                                          const VellumSlotDesc* desc,
                                          const int* dmabuf_fds,
                                          size_t dmabuf_fd_count,
                                          int sync_fd,
                                          GError** error) {
    wait_acquire_sync(self, sync_fd);

    if (self->cogl_ctx == NULL || self->egl_display == EGL_NO_DISPLAY ||
        self->eglCreateImageKHR == NULL || self->eglDestroyImageKHR == NULL) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "EGL DMA-BUF import unavailable on current CoglContext");
        return NULL;
    }

    CoglPixelFormat cogl_fmt;
    if (!drm_format_to_cogl(desc->drm_format, &cogl_fmt)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "unsupported DRM fourcc 0x%08x", desc->drm_format);
        return NULL;
    }

    if (desc->plane_count == 0 || desc->plane_count > VELLUM_MAX_PLANES || dmabuf_fd_count == 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "invalid DMA-BUF plane or fd count");
        return NULL;
    }

    static const EGLint kPlaneFdAttrs[4] = {
        EGL_DMA_BUF_PLANE0_FD_EXT,
        EGL_DMA_BUF_PLANE1_FD_EXT,
        EGL_DMA_BUF_PLANE2_FD_EXT,
        EGL_DMA_BUF_PLANE3_FD_EXT,
    };
    static const EGLint kPlaneOffsetAttrs[4] = {
        EGL_DMA_BUF_PLANE0_OFFSET_EXT,
        EGL_DMA_BUF_PLANE1_OFFSET_EXT,
        EGL_DMA_BUF_PLANE2_OFFSET_EXT,
        EGL_DMA_BUF_PLANE3_OFFSET_EXT,
    };
    static const EGLint kPlanePitchAttrs[4] = {
        EGL_DMA_BUF_PLANE0_PITCH_EXT,
        EGL_DMA_BUF_PLANE1_PITCH_EXT,
        EGL_DMA_BUF_PLANE2_PITCH_EXT,
        EGL_DMA_BUF_PLANE3_PITCH_EXT,
    };
    static const EGLint kPlaneModLoAttrs[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT,
        EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT,
    };
    static const EGLint kPlaneModHiAttrs[4] = {
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT,
        EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT,
    };

    EGLint attrs[64];
    size_t idx = 0;
    attrs[idx++] = EGL_WIDTH;
    attrs[idx++] = (EGLint)desc->width;
    attrs[idx++] = EGL_HEIGHT;
    attrs[idx++] = (EGLint)desc->height;
    attrs[idx++] = EGL_LINUX_DRM_FOURCC_EXT;
    attrs[idx++] = (EGLint)desc->drm_format;

    gboolean has_modifier = (desc->modifier != DRM_FORMAT_MOD_INVALID);
    for (uint32_t p = 0; p < desc->plane_count; ++p) {
        int plane_fd = dmabuf_fds[p < dmabuf_fd_count ? p : 0];
        attrs[idx++] = kPlaneFdAttrs[p];
        attrs[idx++] = plane_fd;
        attrs[idx++] = kPlaneOffsetAttrs[p];
        attrs[idx++] = (EGLint)desc->offsets[p];
        attrs[idx++] = kPlanePitchAttrs[p];
        attrs[idx++] = (EGLint)desc->strides[p];
        if (has_modifier) {
            attrs[idx++] = kPlaneModLoAttrs[p];
            attrs[idx++] = (EGLint)(desc->modifier & 0xFFFFFFFFULL);
            attrs[idx++] = kPlaneModHiAttrs[p];
            attrs[idx++] = (EGLint)(desc->modifier >> 32);
        }
    }
    attrs[idx++] = EGL_NONE;

    EGLImageKHR image = self->eglCreateImageKHR(
        self->egl_display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (image == EGL_NO_IMAGE_KHR) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "eglCreateImageKHR failed (0x%04x)", (unsigned int)eglGetError());
        return NULL;
    }

    CoglTexture* tex = cogl_texture_2d_new_from_egl_image(
        self->cogl_ctx,
        (int)desc->width,
        (int)desc->height,
        cogl_fmt,
        image,
        COGL_EGL_IMAGE_FLAG_NO_GET_DATA,
        error);

    self->eglDestroyImageKHR(self->egl_display, image);
    return tex;
}

static CoglTexture* import_shm_texture(VellumBridge* self,
                                       const VellumSlotDesc* desc,
                                       GError** error) {
    if (self->cogl_ctx == NULL || self->shm_ptr == NULL) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "SHM memfd is not mapped");
        return NULL;
    }

    CoglPixelFormat cogl_fmt;
    if (!drm_format_to_cogl(desc->drm_format, &cogl_fmt)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "unsupported SHM DRM fourcc 0x%08x", desc->drm_format);
        return NULL;
    }

    uint32_t stride = desc->strides[0];
    uint64_t required = (uint64_t)stride * (uint64_t)desc->height;
    if (stride == 0 || desc->shm_offset > self->shm_size ||
        required > self->shm_size - desc->shm_offset) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "SHM frame exceeds mapped memfd bounds");
        return NULL;
    }

    const uint8_t* pixels = ((const uint8_t*)self->shm_ptr) + desc->shm_offset;
    return cogl_texture_2d_new_from_data(
        self->cogl_ctx,
        (int)desc->width,
        (int)desc->height,
        cogl_fmt,
        (int)stride,
        pixels,
        error);
}

static void handle_alloc_pool(VellumBridge* self,
                              const VellumAllocPoolPayload* p,
                              int* fds,
                              size_t fd_count) {
    if (p->generation != self->failure_generation) {
        self->failure_generation = p->generation;
        self->consecutive_dmabuf_failures = 0;
        self->shm_latched = (p->transport_mode == VELLUM_TRANSPORT_SHM);
    }

    if (p->transport_mode == VELLUM_TRANSPORT_SHM && fd_count >= 1 && p->shm_total_size > 0) {
        vellum_bridge_unmap_shm(self);
        void* mapped = mmap(NULL, (size_t)p->shm_total_size, PROT_READ, MAP_SHARED, fds[0], 0);
        if (mapped != MAP_FAILED) {
            self->shm_ptr = mapped;
            self->shm_size = (size_t)p->shm_total_size;
            self->shm_generation = p->generation;
        }
    }
}

static void handle_frame_ready(VellumBridge* self,
                               const VellumSlotDesc* desc,
                               int* fds,
                               size_t fd_count) {
    if (desc->generation != self->failure_generation) {
        self->failure_generation = desc->generation;
        self->consecutive_dmabuf_failures = 0;
        self->shm_latched = FALSE;
    }

    int sync_fd = -1;
    size_t dmabuf_count = desc->dmabuf_fd_count;
    if (desc->has_sync_fd && fd_count > dmabuf_count) {
        sync_fd = fds[dmabuf_count];
        fds[dmabuf_count] = -1; /* ownership handed to wait_acquire_sync */
    }
    if (dmabuf_count > fd_count) {
        dmabuf_count = fd_count;
    }

    GError* err = NULL;
    CoglTexture* tex = NULL;

    if (!self->shm_latched && dmabuf_count > 0) {
        tex = import_dmabuf_texture(self, desc, fds, dmabuf_count, sync_fd, &err);
        if (tex == NULL) {
            self->consecutive_dmabuf_failures += 1;
            int err_code = err ? err->code : -1;
            g_clear_error(&err);

            if (self->consecutive_dmabuf_failures >= self->fallback_threshold) {
                self->shm_latched = TRUE;
                vellum_bridge_send_fallback_shm(
                    self, desc->connector, desc->generation,
                    self->consecutive_dmabuf_failures, err_code, NULL);
            }
            /* Release slot immediately since import failed. */
            vellum_bridge_release_slot(self, desc->connector, desc->slot_id, desc->generation, NULL);
            return;
        }
        self->consecutive_dmabuf_failures = 0;
    } else {
        wait_acquire_sync(self, sync_fd);
        tex = import_shm_texture(self, desc, &err);
        if (tex == NULL) {
            g_clear_error(&err);
            vellum_bridge_release_slot(self, desc->connector, desc->slot_id, desc->generation, NULL);
            return;
        }
    }

    ClutterContent* content = clutter_texture_content_new_from_texture(tex, NULL);
    g_object_unref(tex);

    g_signal_emit(self, signals[SIGNAL_FRAME_READY], 0,
                  desc->connector, desc->slot_id, desc->generation, content);
    g_object_unref(content);
}

static gboolean on_socket_readable(gint fd, GIOCondition cond, gpointer user_data) {
    VellumBridge* self = VELLUM_BRIDGE(user_data);

    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        vellum_bridge_disconnect_socket(self);
        g_signal_emit(self, signals[SIGNAL_DISCONNECTED], 0);
        return G_SOURCE_REMOVE;
    }

    VellumMsgHeader hdr = {0};
    uint8_t payload[VELLUM_MAX_PAYLOAD_BYTES];
    int fds[VELLUM_MAX_RECV_FDS];
    size_t fd_count = 0;

    if (!recv_packet_with_fds(fd, &hdr, payload, sizeof(payload), fds, &fd_count)) {
        vellum_bridge_disconnect_socket(self);
        g_signal_emit(self, signals[SIGNAL_DISCONNECTED], 0);
        return G_SOURCE_REMOVE;
    }

    switch (hdr.type) {
        case VELLUM_MSG_ALLOC_POOL:
            if (hdr.payload_len == sizeof(VellumAllocPoolPayload)) {
                VellumAllocPoolPayload p;
                memcpy(&p, payload, sizeof(p));
                handle_alloc_pool(self, &p, fds, fd_count);
            }
            break;
        case VELLUM_MSG_FRAME_READY:
            if (hdr.payload_len == sizeof(VellumSlotDesc)) {
                VellumSlotDesc desc;
                memcpy(&desc, payload, sizeof(desc));
                handle_frame_ready(self, &desc, fds, fd_count);
            }
            break;
        default:
            break;
    }

    close_fd_array(fds, fd_count);
    return G_SOURCE_CONTINUE;
}

static void vellum_bridge_finalize(GObject* object) {
    VellumBridge* self = VELLUM_BRIDGE(object);
    vellum_bridge_disconnect_socket(self);
    g_clear_object(&self->cogl_ctx);
    G_OBJECT_CLASS(vellum_bridge_parent_class)->finalize(object);
}

static void vellum_bridge_class_init(VellumBridgeClass* klass) {
    GObjectClass* obj_class = G_OBJECT_CLASS(klass);
    obj_class->finalize = vellum_bridge_finalize;

    signals[SIGNAL_FRAME_READY] = g_signal_new(
        "frame-ready",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        NULL, NULL, NULL,
        G_TYPE_NONE,
        4,
        G_TYPE_STRING,
        G_TYPE_UINT,
        G_TYPE_UINT,
        CLUTTER_TYPE_CONTENT);

    signals[SIGNAL_DISCONNECTED] = g_signal_new(
        "disconnected",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        NULL, NULL, NULL,
        G_TYPE_NONE,
        0);
}

static void vellum_bridge_init(VellumBridge* self) {
    self->sock_fd = -1;
    self->sock_source_id = 0;
    self->next_seq = 1;
    self->egl_display = EGL_NO_DISPLAY;
    self->fallback_threshold = VELLUM_DEFAULT_FALLBACK_THRESHOLD;
}

/**
 * vellum_bridge_new:
 * @cogl_ctx: (nullable): The active #CoglContext from ClutterBackend
 *
 * Returns: (transfer full): A new #VellumBridge
 */
VellumBridge* vellum_bridge_new(CoglContext* cogl_ctx) {
    VellumBridge* self = g_object_new(VELLUM_TYPE_BRIDGE, NULL);
    if (cogl_ctx != NULL) {
        self->cogl_ctx = g_object_ref(cogl_ctx);
        resolve_egl_procs(self);
    }
    return self;
}

void vellum_bridge_set_fallback_threshold(VellumBridge* self, guint32 threshold) {
    g_return_if_fail(VELLUM_IS_BRIDGE(self));
    self->fallback_threshold = threshold > 0 ? threshold : VELLUM_DEFAULT_FALLBACK_THRESHOLD;
}

gboolean vellum_bridge_connect_socket(VellumBridge* self, const gchar* socket_path, GError** error) {
    g_return_val_if_fail(VELLUM_IS_BRIDGE(self), FALSE);
    g_return_val_if_fail(socket_path != NULL, FALSE);

    vellum_bridge_disconnect_socket(self);

    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "socket failed: %s", g_strerror(errno));
        return FALSE;
    }

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, socket_path, sizeof(addr.sun_path));

    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        int saved = errno;
        close(fd);
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(saved),
                    "connect failed: %s", g_strerror(saved));
        return FALSE;
    }

    self->sock_fd = fd;
    VellumHelloPayload hello = {
        .role = VELLUM_ROLE_EXTENSION,
        .capabilities = 0,
    };
    if (!send_packet_with_fds(self, VELLUM_MSG_HELLO, &hello, sizeof(hello), NULL, 0, error)) {
        vellum_bridge_disconnect_socket(self);
        return FALSE;
    }

    VellumMsgHeader ack = {0};
    ssize_t n = recv(self->sock_fd, &ack, sizeof(ack), 0);
    if (n != (ssize_t)sizeof(ack) || ack.magic != VELLUM_PROTOCOL_MAGIC || ack.type != VELLUM_MSG_HELLO_ACK) {
        vellum_bridge_disconnect_socket(self);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "invalid HELLO_ACK from vellumd");
        return FALSE;
    }

    self->sock_source_id = g_unix_fd_add(
        self->sock_fd, G_IO_IN | G_IO_HUP | G_IO_ERR, on_socket_readable, self);
    return TRUE;
}

void vellum_bridge_disconnect_socket(VellumBridge* self) {
    g_return_if_fail(VELLUM_IS_BRIDGE(self));
    if (self->sock_source_id != 0) {
        g_source_remove(self->sock_source_id);
        self->sock_source_id = 0;
    }
    vellum_bridge_unmap_shm(self);
    if (self->sock_fd >= 0) {
        close(self->sock_fd);
        self->sock_fd = -1;
    }
    self->consecutive_dmabuf_failures = 0;
    self->shm_latched = FALSE;
}

gboolean vellum_bridge_is_connected(VellumBridge* self) {
    g_return_val_if_fail(VELLUM_IS_BRIDGE(self), FALSE);
    return self->sock_fd >= 0;
}

gboolean vellum_bridge_send_policy(VellumBridge* self,
                                   const gchar* connector,
                                   gboolean paused,
                                   guint32 fps_cap,
                                   guint32 scaling_mode,
                                   guint32 reason_flags,
                                   GError** error) {
    g_return_val_if_fail(VELLUM_IS_BRIDGE(self), FALSE);

    VellumSetPolicyPayload payload = {0};
    if (connector != NULL) {
        g_strlcpy(payload.connector, connector, sizeof(payload.connector));
    }
    payload.paused = paused ? 1U : 0U;
    payload.fps_cap = fps_cap;
    payload.scaling_mode = scaling_mode;
    payload.reason_flags = reason_flags;

    return send_packet_with_fds(self, VELLUM_MSG_SET_POLICY, &payload, sizeof(payload), NULL, 0, error);
}

gboolean vellum_bridge_release_slot(VellumBridge* self,
                                    const gchar* connector,
                                    guint32 slot_id,
                                    guint32 generation,
                                    GError** error) {
    g_return_val_if_fail(VELLUM_IS_BRIDGE(self), FALSE);

    int fence_fd = export_release_fence(self);

    VellumReleaseSlotPayload payload = {0};
    if (connector != NULL) {
        g_strlcpy(payload.connector, connector, sizeof(payload.connector));
    }
    payload.slot_id = slot_id;
    payload.generation = generation;
    payload.has_release_fence_fd = (fence_fd >= 0) ? 1U : 0U;

    gboolean ok = send_packet_with_fds(
        self,
        VELLUM_MSG_RELEASE_SLOT,
        &payload,
        sizeof(payload),
        fence_fd >= 0 ? &fence_fd : NULL,
        fence_fd >= 0 ? 1 : 0,
        error);

    if (fence_fd >= 0) {
        close(fence_fd);
    }
    return ok;
}

gboolean vellum_bridge_send_fallback_shm(VellumBridge* self,
                                         const gchar* connector,
                                         guint32 generation,
                                         guint32 consecutive_failures,
                                         gint32 last_error_code,
                                         GError** error) {
    g_return_val_if_fail(VELLUM_IS_BRIDGE(self), FALSE);

    VellumFallbackShmPayload payload = {0};
    if (connector != NULL) {
        g_strlcpy(payload.connector, connector, sizeof(payload.connector));
    }
    payload.generation = generation;
    payload.consecutive_failures = consecutive_failures;
    payload.last_error_code = last_error_code;

    return send_packet_with_fds(self, VELLUM_MSG_FALLBACK_SHM, &payload, sizeof(payload), NULL, 0, error);
}
