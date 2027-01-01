#ifndef VELLUM_BRIDGE_H
#define VELLUM_BRIDGE_H

#include <clutter/clutter.h>
#include <cogl/cogl.h>
#include <glib-object.h>
#include <stdint.h>

G_BEGIN_DECLS

#define VELLUM_TYPE_BRIDGE (vellum_bridge_get_type())
G_DECLARE_FINAL_TYPE(VellumBridge, vellum_bridge, VELLUM, BRIDGE, GObject)

VellumBridge* vellum_bridge_new(CoglContext* cogl_ctx);

void vellum_bridge_set_fallback_threshold(VellumBridge* self, guint32 threshold);

gboolean vellum_bridge_connect_socket(VellumBridge* self, const gchar* socket_path, GError** error);
void vellum_bridge_disconnect_socket(VellumBridge* self);
gboolean vellum_bridge_is_connected(VellumBridge* self);

gboolean vellum_bridge_send_policy(VellumBridge* self,
                                   const gchar* connector,
                                   gboolean paused,
                                   guint32 fps_cap,
                                   guint32 scaling_mode,
                                   guint32 reason_flags,
                                   GError** error);

gboolean vellum_bridge_release_slot(VellumBridge* self,
                                    const gchar* connector,
                                    guint32 slot_id,
                                    guint32 generation,
                                    GError** error);

gboolean vellum_bridge_send_fallback_shm(VellumBridge* self,
                                         const gchar* connector,
                                         guint32 generation,
                                         guint32 consecutive_failures,
                                         gint32 last_error_code,
                                         GError** error);

G_END_DECLS

#endif /* VELLUM_BRIDGE_H */
