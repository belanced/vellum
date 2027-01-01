#pragma once

#include <functional>

struct sd_bus;
struct sd_bus_slot;

namespace vellum {

// Subscribes to org.freedesktop.login1.Manager PrepareForSleep on the system D-Bus.
class PowerMonitor {
public:
    using SleepCallback = std::function<void(bool going_to_sleep)>;

    PowerMonitor() = default;
    ~PowerMonitor();

    PowerMonitor(const PowerMonitor&) = delete;
    PowerMonitor& operator=(const PowerMonitor&) = delete;

    bool start(SleepCallback cb);
    void stop();
    void poll();

    bool is_active() const { return active_; }

private:
    bool active_ = false;
    SleepCallback callback_;
    sd_bus* bus_ = nullptr;
    sd_bus_slot* slot_ = nullptr;
};

}  // namespace vellum
