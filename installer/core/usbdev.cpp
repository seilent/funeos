#include "usb.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>
#endif
#include <libusb.h>

#include "os.h"
#include "unit.h"

namespace fd::inst {

namespace {

constexpr unsigned kAwakeMs = 1000;

UsbError err(int r)
{
    switch (r) {
    case LIBUSB_SUCCESS:
        return UsbError::Ok;
    case LIBUSB_ERROR_IO:
        return UsbError::Io;
    case LIBUSB_ERROR_PIPE:
        return UsbError::Pipe;
    case LIBUSB_ERROR_TIMEOUT:
        return UsbError::Timeout;
    case LIBUSB_ERROR_NO_DEVICE:
        return UsbError::NoDevice;
    case LIBUSB_ERROR_BUSY:
        return UsbError::Busy;
    case LIBUSB_ERROR_ACCESS:
        return UsbError::Access;
    case LIBUSB_ERROR_NOT_FOUND:
        return UsbError::NotFound;
    case LIBUSB_ERROR_OVERFLOW:
        return UsbError::Overflow;
    case LIBUSB_ERROR_NOT_SUPPORTED:
        return UsbError::NoDriver;
    default:
        return UsbError::Other;
    }
}

bool wanted(uint16_t vid)
{
    return vid == 0x054c || vid == 0x18d1 || vid == 0x0525 || vid == kMtkVid || vid == kRockVid || vid == kAudioVid;
}

bool m500_mtp(const libusb_device_descriptor& dd)
{
    const uint16_t* end = std::end(m500_guess::kMtpAdbPids);
    return dd.idVendor == kGoogleVid && std::find(std::begin(m500_guess::kMtpAdbPids), end, dd.idProduct) != end;
}

bool strings_id(const libusb_device_descriptor& dd)
{
    return dd.idVendor == kRockVid || m500_mtp(dd) || (dd.idVendor == kGoogleVid && dd.idProduct == kRecoveryPid) ||
           (dd.idVendor == kAudioVid && dd.idProduct == kAudioPid);
}

std::string kernel_string(const std::string& id, const char* name)
{
#ifdef __linux__
    std::string s;
    if (!read_file("/sys/bus/usb/devices/" + id + "/" + name, s))
        return "";
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    return s;
#else
    (void)id;
    (void)name;
    return "";
#endif
}

#ifdef _WIN32
std::string bus_desc(const libusb_device_descriptor& dd)
{
    char want[40];
    snprintf(want, sizeof want, "usb\\vid_%04x&pid_%04x&rev_%04x", dd.idVendor, dd.idProduct, dd.bcdDevice);
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE)
        return "";
    std::string out;
    int hits = 0;
    SP_DEVINFO_DATA d = {};
    d.cbSize = sizeof d;
    for (DWORD i = 0; hits < 2 && SetupDiEnumDeviceInfo(set, i, &d); i++) {
        wchar_t ids[1024] = {}, desc[256] = {};
        DEVPROPTYPE type = 0;
        if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, nullptr, (BYTE*)ids,
                                               sizeof ids - 2 * sizeof(wchar_t), nullptr) ||
            lower(narrow(ids)) != want)
            continue;
        hits++;
        if (SetupDiGetDevicePropertyW(set, &d, &DEVPKEY_Device_BusReportedDeviceDesc, &type, (BYTE*)desc,
                                      sizeof desc - sizeof(wchar_t), nullptr, 0) &&
            type == DEVPROP_TYPE_STRING)
            out = narrow(desc);
    }
    SetupDiDestroyDeviceInfoList(set);
    return hits == 1 ? out : "";
}
#endif

void read_string(libusb_device_handle* h, uint8_t index, std::string& s, std::string* why = nullptr)
{
    unsigned char b[256];
    int k = s.empty() && index ? libusb_get_string_descriptor_ascii(h, index, b, sizeof b) : 0;
    if (k > 0)
        s.assign((const char*)b, (size_t)k);
    else if (why && s.empty() && index)
        *why = k < 0 ? usb_step_error("string read", err(k)) : "the string reads empty";
}

std::string path_of(libusb_device* d)
{
    uint8_t ports[8];
    int n = libusb_get_port_numbers(d, ports, sizeof ports);
    std::string s = std::to_string(libusb_get_bus_number(d)) + "-";
    if (n <= 0)
        return s + "addr" + std::to_string(libusb_get_device_address(d));
    for (int i = 0; i < n; i++)
        s += (i ? "." : "") + std::to_string(ports[i]);
    return s;
}

void read_ifaces(libusb_device* dev, UsbDevice& u)
{
    libusb_config_descriptor* cfg = nullptr;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0 || !cfg)
        return;
    for (int k = 0; k < cfg->bNumInterfaces; k++) {
        const libusb_interface& itf = cfg->interface[k];
        if (itf.num_altsetting < 1)
            continue;
        const libusb_interface_descriptor& a = itf.altsetting[0];
        UsbIface f;
        f.number = a.bInterfaceNumber;
        f.cls = a.bInterfaceClass;
        f.sub = a.bInterfaceSubClass;
        f.proto = a.bInterfaceProtocol;
        f.eps = a.bNumEndpoints;
        for (int e = 0; e < a.bNumEndpoints; e++) {
            const libusb_endpoint_descriptor& ep = a.endpoint[e];
            if ((ep.bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK)
                continue;
            if (ep.bEndpointAddress & LIBUSB_ENDPOINT_IN) {
                f.ep_in = ep.bEndpointAddress;
                f.in_size = ep.wMaxPacketSize;
            } else {
                f.ep_out = ep.bEndpointAddress;
                f.out_size = ep.wMaxPacketSize;
            }
        }
        u.ifaces.push_back(f);
    }
    libusb_free_config_descriptor(cfg);
}

class LibUsb : public Transport {
public:
    explicit LibUsb(libusb_context* c) : ctx_(c) {}

    ~LibUsb() override
    {
        close();
        libusb_exit(ctx_);
    }

    std::vector<UsbDevice> list() override
    {
        std::vector<UsbDevice> out;
        libusb_device** devs = nullptr;
        ssize_t n = libusb_get_device_list(ctx_, &devs);
        for (ssize_t i = 0; i < n; i++) {
            libusb_device* dev = devs[i];
            libusb_device_descriptor dd;
            if (libusb_get_device_descriptor(dev, &dd) != 0 || !wanted(dd.idVendor))
                continue;
            UsbDevice u;
            u.id = path_of(dev);
            u.addr = libusb_get_device_address(dev);
            u.vid = dd.idVendor;
            u.pid = dd.idProduct;
            u.bcd = dd.bcdDevice;
            u.bcd_usb = dd.bcdUSB;
            u.configs = dd.bNumConfigurations;
            read_ifaces(dev, u);
            u.serial_named = dd.iSerialNumber != 0;
            u.serial = kernel_string(u.id, "serial");
            if (strings_id(dd)) {
                u.manufacturer = kernel_string(u.id, "manufacturer");
                u.product = kernel_string(u.id, "product");
            }
            bool loader = dd.idVendor == kRockVid && dd.idProduct == kRockLoaderPid;
            libusb_device_handle* own = h_ && !loader && libusb_get_device(h_) == dev ? h_ : nullptr;
            libusb_device_handle* h = own;
            int r = h || dd.idVendor == kMtkVid || loader ? 0 : libusb_open(dev, &h);
            if (h) {
                read_string(h, dd.iSerialNumber, u.serial, &u.serial_error);
                if (strings_id(dd)) {
                    read_string(h, dd.iManufacturer, u.manufacturer);
                    read_string(h, dd.iProduct, u.product);
                }
                if (h != own)
                    libusb_close(h);
            } else if (r != 0) {
                u.access = err(r);
#ifdef _WIN32
                if (r == LIBUSB_ERROR_NOT_FOUND && u.iface(0xff, 0x42, 0x01))
                    u.access = UsbError::NoDriver;
#endif
                if (u.serial_named && u.serial.empty())
                    u.serial_error = usb_step_error("open", u.access);
            }
#ifdef _WIN32
            const uint16_t* mtp = std::find(std::begin(kDX160MtpPids), std::end(kDX160MtpPids), dd.idProduct);
            bool audio = dd.idVendor == kAudioVid && dd.idProduct == kAudioPid;
            bool rock = dd.idVendor == kRockVid && mtp != std::end(kDX160MtpPids);
            if (u.product.empty() && (rock || audio))
                u.product = bus_desc(dd);
            if (u.product.empty() && m500_mtp(dd) && bus_desc(dd) == m500_guess::kProduct)
                u.product = m500_guess::kProduct;
#endif
            out.push_back(u);
        }
        if (devs)
            libusb_free_device_list(devs, 1);
        return out;
    }

    UsbError open(const std::string& id) override
    {
        close();
        libusb_device** devs = nullptr;
        ssize_t n = libusb_get_device_list(ctx_, &devs);
        int r = LIBUSB_ERROR_NO_DEVICE;
        bool bare = false;
        for (ssize_t i = 0; i < n; i++)
            if (path_of(devs[i]) == id) {
                r = libusb_open(devs[i], &h_);
#ifdef _WIN32
                UsbDevice u;
                libusb_device_descriptor dd;
                if (r == LIBUSB_ERROR_NOT_FOUND)
                    read_ifaces(devs[i], u);
                bool mtk = r == LIBUSB_ERROR_NOT_FOUND && libusb_get_device_descriptor(devs[i], &dd) == 0 &&
                           dd.idVendor == kMtkVid && dd.idProduct == kMtkPid;
                bare = (u.ifaces.size() == 1 && u.iface(0xff, 0x06, 0x05)) || mtk;
#endif
                break;
            }
        if (devs)
            libusb_free_device_list(devs, 1);
        if (r != 0) {
            h_ = nullptr;
            return bare ? UsbError::NoDriver : err(r);
        }
        libusb_set_auto_detach_kernel_driver(h_, 1);
        return UsbError::Ok;
    }

    UsbError claim(uint8_t iface) override
    {
        if (!h_)
            return UsbError::NoDevice;
        int r = libusb_claim_interface(h_, iface);
        if (r == 0)
            claimed_.push_back(iface);
        return err(r);
    }

    UsbError bulk_out(uint8_t ep, const void* data, size_t n, unsigned timeout_ms) override
    {
        if (!h_)
            return UsbError::NoDevice;
        int done = 0;
        int r = libusb_bulk_transfer(h_, ep, (unsigned char*)data, (int)n, &done, timeout_ms);
        if (r == 0 && (size_t)done != n)
            return UsbError::Io;
        if (r == LIBUSB_ERROR_TIMEOUT && done > 0)
            return UsbError::Partial;
        return err(r);
    }

    UsbError bulk_in(uint8_t ep, void* data, size_t cap, size_t& got, unsigned timeout_ms) override
    {
        got = 0;
        if (!h_)
            return UsbError::NoDevice;
        int done = 0;
        int r = libusb_bulk_transfer(h_, ep, (unsigned char*)data, (int)cap, &done, timeout_ms);
        if (r == 0 || r == LIBUSB_ERROR_TIMEOUT)
            got = (size_t)done;
        return err(r);
    }

    UsbError control_out(uint8_t type, uint8_t request, uint16_t value, uint16_t index, const void* data, size_t n,
                         unsigned timeout_ms) override
    {
        if (!h_)
            return UsbError::NoDevice;
        if (n > 0xffff)
            return UsbError::Overflow;
        if (n && !data)
            return UsbError::Other;
        int r = libusb_control_transfer(h_, (uint8_t)(type & ~LIBUSB_ENDPOINT_IN), request, value, index,
                                        (unsigned char*)data, (uint16_t)n, timeout_ms);
        if (r >= 0)
            return (size_t)r == n ? UsbError::Ok : UsbError::Io;
        return err(r);
    }

    UsbError reset() override
    {
        if (!h_)
            return UsbError::NoDevice;
        return err(libusb_reset_device(h_));
    }

    void stay_awake() override
    {
        if (!h_ || awake_.joinable())
            return;
        rest_ = false;
        awake_ = std::thread([this, h = h_] {
            unsigned char b[2];
            while (!rest_) {
                int r = libusb_control_transfer(h, LIBUSB_ENDPOINT_IN, LIBUSB_REQUEST_GET_STATUS, 0, 0, b, sizeof b, kAwakeMs);
                if (r == LIBUSB_ERROR_NO_DEVICE)
                    return;
                if (r < 0)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }

    void rest() override
    {
        rest_ = true;
        if (awake_.joinable())
            awake_.join();
    }

    void close() override
    {
        if (!h_)
            return;
        rest();
        for (uint8_t i : claimed_)
            libusb_release_interface(h_, i);
        claimed_.clear();
        libusb_close(h_);
        h_ = nullptr;
    }

private:
    libusb_context* ctx_;
    libusb_device_handle* h_ = nullptr;
    std::vector<uint8_t> claimed_;
    std::atomic<bool> rest_{false};
    std::thread awake_;
};

}

std::unique_ptr<Transport> usb_transport(std::string& why)
{
    libusb_context* c = nullptr;
    int r = libusb_init_context(&c, nullptr, 0);
    if (r != 0) {
        why = std::string("libusb: ") + libusb_error_name(r);
        return nullptr;
    }
    return std::unique_ptr<Transport>(new LibUsb(c));
}

}
