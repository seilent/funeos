#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fd::inst {

enum class UsbError { Ok, Io, Pipe, Timeout, Partial, NoDevice, Busy, Access, NotFound, Overflow, NoDriver, Other };

inline const char* usb_error_name(UsbError e)
{
    switch (e) {
    case UsbError::Ok:
        return "ok";
    case UsbError::Io:
        return "io";
    case UsbError::Pipe:
        return "pipe";
    case UsbError::Timeout:
        return "timeout";
    case UsbError::Partial:
        return "partial";
    case UsbError::NoDevice:
        return "no device";
    case UsbError::Busy:
        return "busy";
    case UsbError::Access:
        return "access";
    case UsbError::NotFound:
        return "not found";
    case UsbError::Overflow:
        return "overflow";
    case UsbError::NoDriver:
        return "no driver";
    case UsbError::Other:
        break;
    }
    return "other";
}

inline std::string usb_step_error(const char* step, UsbError e) { return std::string(step) + ": " + usb_error_name(e); }

struct UsbIface {
    uint8_t number = 0, cls = 0, sub = 0, proto = 0, ep_in = 0, ep_out = 0, eps = 0;
    uint16_t in_size = 0, out_size = 0;
};

struct UsbDevice {
    std::string id, serial, manufacturer, product, serial_error;
    uint16_t vid = 0, pid = 0, bcd = 0, bcd_usb = 0;
    uint8_t configs = 0, addr = 0;
    UsbError access = UsbError::Ok;
    bool serial_named = true;
    std::vector<UsbIface> ifaces;

    const UsbIface* iface(uint8_t cls, uint8_t sub, uint8_t proto) const
    {
        for (const UsbIface& i : ifaces)
            if (i.cls == cls && i.sub == sub && i.proto == proto)
                return &i;
        return nullptr;
    }
};

struct UsbEvent {
    bool attached = false;
    std::string id;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual std::vector<UsbDevice> list() = 0;
    virtual UsbError open(const std::string& id) = 0;
    virtual UsbError claim(uint8_t iface) = 0;
    virtual UsbError bulk_out(uint8_t ep, const void* data, size_t n, unsigned timeout_ms) = 0;
    virtual UsbError bulk_in(uint8_t ep, void* data, size_t cap, size_t& got, unsigned timeout_ms) = 0;
    virtual UsbError control_out(uint8_t type, uint8_t request, uint16_t value, uint16_t index, const void* data,
                                 size_t n, unsigned timeout_ms) = 0;
    virtual UsbError reset() { return UsbError::NotFound; }
    virtual void stay_awake() {}
    virtual void rest() {}
    virtual void close() = 0;

    std::vector<UsbEvent> events()
    {
        std::set<std::string> now;
        for (const UsbDevice& d : list())
            now.insert(d.id);
        std::vector<UsbEvent> out;
        for (const std::string& id : seen_)
            if (!now.count(id))
                out.push_back({false, id});
        for (const std::string& id : now)
            if (!seen_.count(id))
                out.push_back({true, id});
        seen_ = now;
        return out;
    }

private:
    std::set<std::string> seen_;
};

std::unique_ptr<Transport> usb_transport(std::string& why);

}
