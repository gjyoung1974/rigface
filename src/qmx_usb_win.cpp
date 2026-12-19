// Finding a QMX and its sound card on Windows: the device tree for its COM
// port, the sound devices' names for its card.
//
// The radio is a composite USB device: one node for the whole of it, which
// has the product name the radio reports, and under that a node for each of
// its serial ports and one for the sound card. A serial port's node says
// which COM port it is; its parent tells one radio's ports from another's.
//
// The sound card is taken by name ("... (QMX Transceiver)"), which does not
// say which radio it belongs to: with two QMXs plugged in, each one's audio
// devices have to be chosen in the panel.
#ifdef _WIN32
#include "qmx.h"

#include <algorithm>
#include <cctype>

#include <windows.h>
#include <initguid.h>                      // the GUIDs below are defined here, not only declared

#include <cfgmgr32.h>
#include <devguid.h>
#include <devpkey.h>
#include <setupapi.h>

namespace rigface::qmx {

namespace {

struct Serial {
    std::string com;                       // COM5
    std::string instance;                  // USB\VID_0483&PID_A34C&MI_00\7&2F1A...
    std::string radio;                     // the same of the device it is a part of
    std::string product;                   // what the radio calls itself
    std::string text;                      // everything said about it, in lower case
};

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return text;
}

std::string utf8(const wchar_t *wide)
{
    char out[512] = "";
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, sizeof out - 1, nullptr, nullptr);
    return out;
}

std::string registry_property(HDEVINFO set, SP_DEVINFO_DATA &dev, DWORD property)
{
    char text[1024] = "";                  // of a list, the first is taken
    SetupDiGetDeviceRegistryPropertyA(set, &dev, property, nullptr, reinterpret_cast<BYTE *>(text),
                                      sizeof text - 1, nullptr);
    return text;
}

/// The name the device itself reports on the bus, or empty.
std::string reported_name(DEVINST node)
{
    wchar_t wide[256] = L"";
    ULONG size = sizeof wide - sizeof(wchar_t);
    DEVPROPTYPE type = 0;
    if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_BusReportedDeviceDesc, &type,
                                 reinterpret_cast<BYTE *>(wide), &size, 0) != CR_SUCCESS
        || type != DEVPROP_TYPE_STRING)
        return "";
    return utf8(wide);
}

std::vector<Serial> serial_ports()
{
    std::vector<Serial> out;
    const HDEVINFO set = SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE)
        return out;
    SP_DEVINFO_DATA dev = {};
    dev.cbSize = sizeof dev;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
        Serial s;
        const HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key != INVALID_HANDLE_VALUE) {
            char name[64];
            DWORD len = sizeof name - 1, type = 0;
            if (RegQueryValueExA(key, "PortName", nullptr, &type, reinterpret_cast<BYTE *>(name), &len)
                    == ERROR_SUCCESS
                && type == REG_SZ) {
                name[len] = '\0';
                s.com = name;
            }
            RegCloseKey(key);
        }
        if (s.com.rfind("COM", 0) != 0)    // the class has the printer ports too
            continue;
        char id[MAX_DEVICE_ID_LEN + 1] = "";
        if (CM_Get_Device_IDA(dev.DevInst, id, sizeof id, 0) == CR_SUCCESS)
            s.instance = id;
        s.text = registry_property(set, dev, SPDRP_HARDWAREID) + " "
                 + registry_property(set, dev, SPDRP_MFG) + " "
                 + registry_property(set, dev, SPDRP_FRIENDLYNAME) + " "
                 + reported_name(dev.DevInst);
        DEVINST parent = 0;
        if (CM_Get_Parent(&parent, dev.DevInst, 0) == CR_SUCCESS) {
            if (CM_Get_Device_IDA(parent, id, sizeof id, 0) == CR_SUCCESS)
                s.radio = id;
            s.product = reported_name(parent);
            s.text += " " + s.product;
        }
        s.text = lower(s.text);
        out.push_back(std::move(s));
    }
    SetupDiDestroyDeviceInfoList(set);
    // a radio's ports in the order of its USB interfaces: the first is CAT
    std::sort(out.begin(), out.end(), [](const Serial &a, const Serial &b) {
        return a.radio != b.radio ? a.radio < b.radio : a.instance < b.instance;
    });
    return out;
}

bool is_qmx(const Serial &s)
{
    // vendor 0x0483, product 0xA34C, or by what it calls itself
    return s.text.find("vid_0483&pid_a34c") != std::string::npos
        || s.text.find("qrp labs") != std::string::npos || s.text.find("qmx") != std::string::npos;
}

Port port_of(const std::string &tty, const Serial &s)
{
    Port p{tty, "", "", s.product.empty() ? "QMX" : s.product};
    // the I/Q is wanted as it comes: the least buffering the system has
    for (const AudioDevice &d : audio_devices(true))
        if (is_qmx_device(d.name) && p.audio_in.empty())
            p.audio_in = d.element + " low-latency=true";
    for (const AudioDevice &d : audio_devices(false))
        if (is_qmx_device(d.name) && p.audio_out.empty())
            p.audio_out = d.element;
    return p;
}

bool same_port(const std::string &a, const std::string &b)
{
    const auto bare = [](const std::string &name) {        // \\.\COM12 is COM12
        return lower(name.rfind("\\\\.\\", 0) == 0 ? name.substr(4) : name);
    };
    return bare(a) == bare(b);
}

}  // namespace

std::vector<Port> find()
{
    std::vector<Port> out;
    std::vector<std::string> seen;
    for (const Serial &s : serial_ports()) {
        // a QMX can show up to three serial ports
        if (!is_qmx(s) || std::find(seen.begin(), seen.end(), s.radio) != seen.end())
            continue;
        seen.push_back(s.radio);
        out.push_back(port_of(s.com, s));
    }
    return out;
}

Port port_at(const std::string &tty)
{
    for (const Serial &s : serial_ports())
        if (same_port(s.com, tty))
            return port_of(tty, s);
    return {tty, "", "", "QMX"};
}

}  // namespace rigface::qmx
#endif
