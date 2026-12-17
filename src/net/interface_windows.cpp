// Network interfaces and multicast on Windows, ported from Go 1.27.3's
// net/interface_windows.go (GetAdaptersAddresses), sockoptip4_windows.go,
// sockoptip4_posix.go, sockoptip6_posix.go and sockopt_posix.go
// (interfaceToIPv4Addr).
#if defined(_WIN32)

#include "dial.hpp"
#include "interface.hpp"

#include <gopp/os.hpp>
#include <gopp/runtime.hpp>

#include <iphlpapi.h>

#include <cstring>
#include <vector>

namespace gopp::net {

namespace {

// ipv6IfIndex is a substitute for ifIndex.
int indexOf(const IP_ADAPTER_ADDRESSES* aa) { return static_cast<int>(aa->IfIndex != 0 ? aa->IfIndex : aa->Ipv6IfIndex); }

string utf16PtrToString(const wchar_t* p) {
    if (!p) return {};
    std::size_t n = 0;
    while (p[n]) n++;
    return syscall::UTF16ToString(std::span(reinterpret_cast<const uint16*>(p), n));
}

// The IP of a SOCKET_ADDRESS, or empty if it isn't IPv4 or IPv6.
IP socketAddressIP(const SOCKET_ADDRESS& a) {
    if (!a.lpSockaddr) return {};
    if (a.lpSockaddr->sa_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(a.lpSockaddr);
        const auto* b = reinterpret_cast<const byte*>(&in->sin_addr);
        return IPv4(b[0], b[1], b[2], b[3]);
    }
    if (a.lpSockaddr->sa_family == AF_INET6) {
        const auto* in6 = reinterpret_cast<const sockaddr_in6*>(a.lpSockaddr);
        return IP(slice<byte>::of(std::span(reinterpret_cast<const byte*>(&in6->sin6_addr), IPv6len)));
    }
    return {};
}

// Go's interfaceMulticastAddrTable.
std::pair<std::vector<ptr<Addr>>, error> interfaceMulticastAddrTable(const Interface* ifi) {
    std::vector<byte> buf;
    auto [aas, err] = adapterAddresses(buf);
    if (err) return {{}, err};
    std::vector<ptr<Addr>> ifat;
    for (auto* aa : aas) {
        if (ifi && ifi->Index != indexOf(aa)) continue;
        for (auto* pmul = aa->FirstMulticastAddress; pmul; pmul = pmul->Next) {
            if (IP ip = socketAddressIP(pmul->Address); !ip.empty()) ifat.push_back(make_ptr<IPAddr>(ip));
        }
    }
    return {ifat, nullptr};
}

// Go's interfaceToIPv4Addr: the interface's first IPv4 address; IPv4zero
// for no interface.
std::pair<IP, error> interfaceToIPv4Addr(const Interface* ifi) {
    if (!ifi) return {IPv4zero, nullptr};
    auto [ifat, err] = ifi->Addrs();
    if (err) return {{}, err};
    for (auto& ifa : ifat) {
        if (auto* n = dynamic_cast<IPNet*>(ifa.get())) {
            if (IP ip4 = n->IP.To4(); !ip4.empty()) return {ip4, nullptr};
        } else if (auto* a = dynamic_cast<IPAddr*>(ifa.get())) {
            if (IP ip4 = a->IP.To4(); !ip4.empty()) return {ip4, nullptr};
        }
    }
    return {{}, errors::New("no such network interface")};
}

error setsockoptBytes(netfd& fd, int level, int name, const void* v, int len) {
    error serr;
    error err = fd.rawControl([&](uintptr s) {
        serr = syscall::Setsockopt(s, level, name, std::span(static_cast<const byte*>(v), static_cast<std::size_t>(len)));
    });
    if (err) return err;
    return serr ? os::NewSyscallError("setsockopt", serr) : nullptr;
}

}  // namespace

// Go's adapterAddresses: the adapters, with their prefixes and gateways.
// The buffer holds them as long as it lives.
std::pair<std::vector<IP_ADAPTER_ADDRESSES*>, error> adapterAddresses(std::vector<byte>& buf) {
    ULONG l = 15000;  // the recommended initial size
    for (;;) {
        buf.assign(l, byte(0));
        constexpr ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
        ULONG r;
        {
            runtime::blockingCall b;
            r = ::GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &l);
        }
        if (r == NO_ERROR) {
            if (l == 0) return {{}, nullptr};
            break;
        }
        if (r != ERROR_BUFFER_OVERFLOW || l <= buf.size()) {
            return {{}, os::NewSyscallError("getadaptersaddresses", errnoError(static_cast<int>(r)))};
        }
    }
    std::vector<IP_ADAPTER_ADDRESSES*> aas;
    for (auto* aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); aa; aa = aa->Next) aas.push_back(aa);
    return {aas, nullptr};
}

std::pair<std::vector<Interface>, error> interfaceTable(int ifindex) {
    std::vector<byte> buf;
    auto [aas, err] = adapterAddresses(buf);
    if (err) return {{}, err};
    std::vector<Interface> ift;
    for (auto* aa : aas) {
        int index = indexOf(aa);
        if (ifindex != 0 && ifindex != index) continue;
        Interface ifi;
        ifi.Index = index;
        ifi.Name = utf16PtrToString(aa->FriendlyName);
        unsigned f = 0;
        if (aa->OperStatus == IfOperStatusUp) f |= FlagUp | FlagRunning;
        // Link-layer services inferred from the media type, as Go does.
        switch (aa->IfType) {
        case IF_TYPE_ETHERNET_CSMACD:
        case IF_TYPE_ISO88025_TOKENRING:
        case IF_TYPE_IEEE80211:
        case IF_TYPE_IEEE1394:
            f |= FlagBroadcast | FlagMulticast;
            break;
        case IF_TYPE_PPP:
        case IF_TYPE_TUNNEL:
            f |= FlagPointToPoint | FlagMulticast;
            break;
        case IF_TYPE_SOFTWARE_LOOPBACK:
            f |= FlagLoopback | FlagMulticast;
            break;
        case IF_TYPE_ATM:
            f |= FlagBroadcast | FlagPointToPoint | FlagMulticast;
            break;
        }
        ifi.Flags = Flags(f);
        ifi.MTU = aa->Mtu == 0xffffffff ? -1 : static_cast<int>(aa->Mtu);
        if (aa->PhysicalAddressLength > 0) {
            ifi.HardwareAddr = HardwareAddr(slice<byte>::of(
                std::span(reinterpret_cast<const byte*>(aa->PhysicalAddress), aa->PhysicalAddressLength)));
        }
        ift.push_back(std::move(ifi));
        if (ifindex == index) break;
    }
    return {ift, nullptr};
}

std::pair<std::vector<ptr<Addr>>, error> interfaceAddrTable(const Interface* ifi) {
    std::vector<byte> buf;
    auto [aas, err] = adapterAddresses(buf);
    if (err) return {{}, err};
    std::vector<ptr<Addr>> ifat;
    for (auto* aa : aas) {
        if (ifi && ifi->Index != indexOf(aa)) continue;
        for (auto* puni = aa->FirstUnicastAddress; puni; puni = puni->Next) {
            IP ip = socketAddressIP(puni->Address);
            if (ip.empty()) continue;
            int bits = puni->Address.lpSockaddr->sa_family == AF_INET6 ? 8 * IPv6len : 8 * IPv4len;
            ifat.push_back(make_ptr<IPNet>(ip, CIDRMask(puni->OnLinkPrefixLength, bits)));
        }
        for (auto* pany = aa->FirstAnycastAddress; pany; pany = pany->Next) {
            if (IP ip = socketAddressIP(pany->Address); !ip.empty()) ifat.push_back(make_ptr<IPAddr>(ip));
        }
    }
    return {ifat, nullptr};
}

std::pair<std::vector<ptr<Addr>>, error> Interface::MulticastAddrs() const {
    auto [ifat, err] = interfaceMulticastAddrTable(this);
    if (err) {
        auto e = make_ptr<OpError>();
        e->Op = string::fromStatic("route");
        e->Net = string::fromStatic("ip+net");
        e->Err = err;
        return {ifat, e};
    }
    return {ifat, nullptr};
}

error listenIPv4MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip) {
    if (ifi) {
        // Go's setIPv4MulticastInterface: the interface's IPv4 address.
        auto [ifip, err] = interfaceToIPv4Addr(ifi);
        if (err) return os::NewSyscallError("setsockopt", err);
        in_addr a{};
        std::memcpy(&a, ifip.To4().data(), 4);
        if (error err = setsockoptBytes(fd, IPPROTO_IP, IP_MULTICAST_IF, &a, sizeof a)) return err;
    }
    DWORD off = 0;
    if (error err = setsockoptBytes(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &off, sizeof off)) return err;
    // Go's joinIPv4Group with setIPv4MreqToInterface.
    ip_mreq mreq{};
    std::memcpy(&mreq.imr_multiaddr, ip.data(), 4);
    if (ifi) {
        auto [ifip, err] = interfaceToIPv4Addr(ifi);
        if (err) return os::NewSyscallError("setsockopt", err);
        std::memcpy(&mreq.imr_interface, ifip.To4().data(), 4);
    }
    return setsockoptBytes(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof mreq);
}

error listenIPv6MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip) {
    if (ifi) {
        DWORD v = static_cast<DWORD>(ifi->Index);
        if (error err = setsockoptBytes(fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &v, sizeof v)) return err;
    }
    DWORD off = 0;
    if (error err = setsockoptBytes(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &off, sizeof off)) return err;
    ipv6_mreq mreq{};
    std::memcpy(&mreq.ipv6mr_multiaddr, ip.To16().data(), 16);
    if (ifi) mreq.ipv6mr_interface = static_cast<ULONG>(ifi->Index);
    return setsockoptBytes(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq, sizeof mreq);
}

}  // namespace gopp::net

#endif  // _WIN32
