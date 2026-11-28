// Finding a QMX and its sound card on Linux: sysfs and ALSA card numbers.
#include "qmx.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace rigface::qmx {

namespace {

std::string read_file(const fs::path &path)
{
    std::ifstream f(path);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1])))
        --b;
    return text.substr(a, b - a);
}

/// sysfs directory of the USB device behind /dev/ttyACMn, or empty.
fs::path usb_device(const std::string &tty)
{
    std::error_code ec;
    fs::path real = fs::weakly_canonical(tty, ec);
    if (ec)
        real = tty;
    fs::path node = fs::path("/sys/class/tty") / real.filename() / "device";
    if (!fs::exists(node, ec))
        return {};
    fs::path dev = fs::canonical(node, ec);
    return ec ? fs::path() : dev.parent_path();
}

/// ALSA card number of the sound card on the same USB device, or -1.
int card_of(const fs::path &usb)
{
    std::vector<fs::path> cards;
    std::error_code ec;
    for (const auto &iface : fs::directory_iterator(usb, ec)) {
        std::error_code ec2;
        for (const auto &e : fs::directory_iterator(iface.path() / "sound", ec2))
            if (e.path().filename().string().rfind("card", 0) == 0)
                cards.push_back(e.path());
    }
    std::sort(cards.begin(), cards.end());
    for (const fs::path &p : cards) {
        const std::string digits = p.filename().string().substr(4);
        if (!digits.empty() && digits.size() < 9
            && std::all_of(digits.begin(), digits.end(),
                           [](unsigned char c) { return std::isdigit(c); }))
            return std::stoi(digits);
    }
    return -1;
}

Port port_of(const std::string &tty, const fs::path &usb, const std::string &name)
{
    const int card = usb.empty() ? -1 : card_of(usb);
    if (card < 0)
        return {tty, "", "", name};
    const std::string hw = "hw:" + std::to_string(card) + ",0";
    return {tty, "alsasrc device=" + hw + " latency-time=20000", "alsasink device=" + hw, name};
}

}  // namespace

std::vector<Port> find()
{
    std::vector<Port> out;
    std::vector<std::string> ttys;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator("/sys/class/tty", ec)) {
        std::string name = e.path().filename().string();
        if (name.rfind("ttyACM", 0) == 0)
            ttys.push_back(name);
    }
    std::sort(ttys.begin(), ttys.end(), [](const std::string &a, const std::string &b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    std::vector<fs::path> seen;
    for (const std::string &name : ttys) {
        std::string tty = "/dev/" + name;
        fs::path usb = usb_device(tty);
        // a QMX can show up to three serial ports
        if (usb.empty() || std::find(seen.begin(), seen.end(), usb) != seen.end())
            continue;
        std::string product = read_file(usb / "product");
        std::string text = read_file(usb / "manufacturer") + " " + product;
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (text.find("qrp labs") != std::string::npos || text.find("qmx") != std::string::npos) {
            seen.push_back(usb);
            out.push_back(port_of(tty, usb, product.empty() ? "QMX" : product));
        }
    }
    return out;
}

Port port_at(const std::string &tty)
{
    return port_of(tty, usb_device(tty), "QMX");
}

}  // namespace rigface::qmx
