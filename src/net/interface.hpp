// Network interfaces' platform parts: interface_linux.cpp (netlink,
// /proc/net/igmp), interface_darwin.cpp (the routing table's sysctls) and interface_windows.cpp (GetAdaptersAddresses).
#pragma once

#include "fd.hpp"

#include <gopp/net.hpp>

#if defined(_WIN32)
#include <iphlpapi.h>
#endif

#include <string_view>
#include <vector>

namespace gopp::net {

// Go's interfaceTable: the interfaces, or the one of ifindex if it isn't 0.
std::pair<std::vector<Interface>, error> interfaceTable(int ifindex);
// Go's interfaceAddrTable: the addresses of ifi, or of all interfaces.
std::pair<std::vector<ptr<Addr>>, error> interfaceAddrTable(const Interface* ifi);

// xtoi2: the hex byte at s, followed by e (or the end).
inline bool xtoi2(std::string_view s, char e, byte* out) {
    if (s.size() > 2 && s[2] != e) return false;
    if (s.size() < 2) return false;
    int v = 0;
    for (int i = 0; i < 2; i++) {
        char c = s[std::size_t(i)];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        v = v * 16 + d;
    }
    *out = byte(v);
    return true;
}

// Go's listenIPv4MulticastUDP and listenIPv6MulticastUDP: joins the group
// ip on ifi (the default interface if null).
error listenIPv4MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip);
error listenIPv6MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip);

#if defined(_WIN32)
// Go's adapterAddresses: the adapters (GetAdaptersAddresses, with their
// prefixes and gateways), which live in buf.
std::pair<std::vector<IP_ADAPTER_ADDRESSES*>, error> adapterAddresses(std::vector<byte>& buf);
#endif

}  // namespace gopp::net
