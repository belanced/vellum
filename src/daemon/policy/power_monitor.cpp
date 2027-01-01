#include "daemon/policy/power_monitor.hpp"

#ifdef VELLUM_HAVE_SYSTEMD
#include <systemd/sd-bus.h>
#endif

namespace vellum {

#ifdef VELLUM_HAVE_SYSTEMD
namespace {

int on_prepare_for_sleep(sd_bus_message* msg, void* userdata, sd_bus_error* /*ret_error*/) {
    auto* cb = static_cast<PowerMonitor::SleepCallback*>(userdata);
    int going_to_sleep = 0;
    if (sd_bus_message_read(msg, "b", &going_to_sleep) >= 0 && cb && *cb) {
        (*cb)(going_to_sleep != 0);
    }
    return 0;
}

}  // namespace
#endif

PowerMonitor::~PowerMonitor() {
    stop();
}

bool PowerMonitor::start(SleepCallback cb) {
    stop();
    callback_ = std::move(cb);

#ifdef VELLUM_HAVE_SYSTEMD
    if (sd_bus_open_system(&bus_) < 0) {
        bus_ = nullptr;
        return false;
    }

    const int rc = sd_bus_match_signal(
        bus_,
        &slot_,
        "org.freedesktop.login1",
        "/org/freedesktop/login1",
        "org.freedesktop.login1.Manager",
        "PrepareForSleep",
        on_prepare_for_sleep,
        &callback_);
    if (rc < 0) {
        stop();
        return false;
    }

    active_ = true;
    return true;
#else
    return false;
#endif
}

void PowerMonitor::stop() {
#ifdef VELLUM_HAVE_SYSTEMD
    if (slot_) {
        sd_bus_slot_unref(slot_);
        slot_ = nullptr;
    }
    if (bus_) {
        sd_bus_unref(bus_);
        bus_ = nullptr;
    }
#endif
    active_ = false;
}

void PowerMonitor::poll() {
#ifdef VELLUM_HAVE_SYSTEMD
    if (!bus_) return;
    while (sd_bus_process(bus_, nullptr) > 0) {
    }
#endif
}

}  // namespace vellum
