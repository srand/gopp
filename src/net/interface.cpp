// Network interfaces and multicast, ported from Go 1.27.3's net/interface.go,
// mac.go and the multicast parts of udpsock.go and udpsock_posix.go. The
// tables of interfaces and joining groups are the platform's
// (interface.hpp).
#include "dial.hpp"
#include "interface.hpp"

#include <gopp/os.hpp>

#include <cstring>

namespace gopp::net {

namespace {

const error errInvalidInterfaceIndex = errors::detail::forever(errors::New("invalid network interface index"));
const error errInvalidInterfaceName = errors::detail::forever(errors::New("invalid network interface name"));
const error errNoSuchInterface = errors::detail::forever(errors::New("no such network interface"));

error routeError(error err) {
    auto e = make_ptr<OpError>();
    e->Op = string::fromStatic("route");
    e->Net = string::fromStatic("ip+net");
    e->Err = std::move(err);
    return e;
}

}  // namespace

// ---------------------------------------------------------------------------
// mac.go

string HardwareAddr::String() const {
    if (empty()) return {};
    constexpr std::string_view hexDigit = "0123456789abcdef";
    std::string buf;
    for (std::size_t i = 0; i < size(); i++) {
        if (i > 0) buf += ':';
        buf += hexDigit[(*this)[i] >> 4];
        buf += hexDigit[(*this)[i] & 0xF];
    }
    return string(buf);
}

std::pair<HardwareAddr, error> ParseMAC(std::string_view s) {
    auto fail = [&] {
        return std::pair<HardwareAddr, error>{{}, make_ptr<AddrError>(string::fromStatic("invalid MAC address"), string(s))};
    };
    if (s.size() < 12) return fail();
    HardwareAddr hw;
    if (s[2] == ':' || s[2] == '-') {
        if ((s.size() + 1) % 3 != 0) return fail();
        std::size_t n = (s.size() + 1) / 3;
        if (n != 6 && n != 8 && n != 20) return fail();
        hw = HardwareAddr(slice<byte>::make(n));
        for (std::size_t x = 0, i = 0; i < n; i++, x += 3) {
            if (!xtoi2(s.substr(x), s[2], &hw[i])) return fail();
        }
    } else if (s[4] == '.') {
        if ((s.size() + 1) % 5 != 0) return fail();
        std::size_t n = 2 * (s.size() + 1) / 5;
        if (n != 6 && n != 8 && n != 20) return fail();
        hw = HardwareAddr(slice<byte>::make(n));
        for (std::size_t x = 0, i = 0; i < n; i += 2, x += 5) {
            if (!xtoi2(s.substr(x, 2), 0, &hw[i])) return fail();
            if (!xtoi2(s.substr(x + 2), s[4], &hw[i + 1])) return fail();
        }
    } else {
        if (s.size() % 2 != 0) return fail();
        std::size_t n = s.size() / 2;
        if (n != 6 && n != 8 && n != 20) return fail();
        hw = HardwareAddr(slice<byte>::make(n));
        for (std::size_t x = 0, i = 0; i < n; i++, x += 2) {
            if (!xtoi2(s.substr(x, 2), 0, &hw[i])) return fail();
        }
    }
    return {hw, nullptr};
}

// ---------------------------------------------------------------------------
// interface.go

string Flags::String() const {
    static const char* const flagNames[] = {"up", "broadcast", "loopback", "pointtopoint", "multicast", "running"};
    std::string s;
    for (int i = 0; i < 6; i++) {
        if (v & (1u << i)) {
            if (!s.empty()) s += "|";
            s += flagNames[i];
        }
    }
    if (s.empty()) s = "0";
    return string(s);
}

std::pair<std::vector<ptr<Addr>>, error> Interface::Addrs() const {
    auto [ifat, err] = interfaceAddrTable(this);
    if (err) return {ifat, routeError(err)};
    return {ifat, nullptr};
}

std::pair<std::vector<Interface>, error> Interfaces() {
    auto [ift, err] = interfaceTable(0);
    if (err) return {{}, routeError(err)};
    return {ift, nullptr};
}

std::pair<std::vector<ptr<Addr>>, error> InterfaceAddrs() {
    auto [ifat, err] = interfaceAddrTable(nullptr);
    if (err) return {ifat, routeError(err)};
    return {ifat, nullptr};
}

std::pair<ptr<Interface>, error> InterfaceByIndex(int index) {
    if (index <= 0) return {nullptr, routeError(errInvalidInterfaceIndex)};
    auto [ift, err] = interfaceTable(index);
    if (err) return {nullptr, routeError(err)};
    for (auto& ifi : ift) {
        if (ifi.Index == index) return {make_ptr<Interface>(ifi), nullptr};
    }
    return {nullptr, routeError(errNoSuchInterface)};
}

std::pair<ptr<Interface>, error> InterfaceByName(std::string_view name) {
    if (name.empty()) return {nullptr, routeError(errInvalidInterfaceName)};
    auto [ift, err] = interfaceTable(0);
    if (err) return {nullptr, routeError(err)};
    for (auto& ifi : ift) {
        if (ifi.Name.view() == name) return {make_ptr<Interface>(ifi), nullptr};
    }
    return {nullptr, routeError(errNoSuchInterface)};
}
// ---------------------------------------------------------------------------
// Multicast


std::pair<ptr<UDPConn>, error> ListenMulticastUDP(std::string_view network, const ptr<Interface>& ifi,
                                                  const ptr<UDPAddr>& gaddr) {
    string net(network);
    if (network != "udp" && network != "udp4" && network != "udp6") {
        return {nullptr, opError("listen", net, nullptr, gaddr, make_ptr<UnknownNetworkError>(net))};
    }
    if (!gaddr || gaddr->IP.empty()) return {nullptr, opError("listen", net, nullptr, gaddr, errMissingAddress)};
    sysListener sl{.lc = {}, .network = net, .address = gaddr->String()};
    auto ctx = context::Background();
    auto [fd, err] = internetSocket(ctx, network, gaddr.get(), nullptr, SOCK_DGRAM, 0, "listen", sl.ctrlCtxFn());
    if (err) return {nullptr, opError("listen", net, nullptr, gaddr, err)};
    auto c = make_ptr<UDPConn>(fd);
    if (IP ip4 = gaddr->IP.To4(); !ip4.empty()) err = listenIPv4MulticastUDP(*fd, ifi.get(), ip4);
    else err = listenIPv6MulticastUDP(*fd, ifi.get(), gaddr->IP);
    if (err) {
        c->Close();
        return {nullptr, opError("listen", net, nullptr, gaddr, err)};
    }
    return {c, nullptr};
}

}  // namespace gopp::net
