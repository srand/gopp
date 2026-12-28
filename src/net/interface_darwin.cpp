// Network interfaces and multicast on macOS, after Go 1.27.3's
// net/interface_bsd.go, interface_darwin.go, sockoptip4_bsdvar.go,
// sockoptip4_posix.go and sockoptip6_posix.go, and internal/routebsd (the
// messages of the routing table's sysctls).
#if defined(__APPLE__)

#include "dial.hpp"
#include "interface.hpp"

#include <gopp/os.hpp>

#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <optional>

namespace gopp::net {

namespace {

// routebsd.FetchRIBMessages: the messages of a sysctl of the routing
// table (NET_RT_IFLIST, NET_RT_IFLIST2) about the interface ifindex, or all
// of them if it is 0.
std::pair<std::vector<byte>, error> fetchRIB(int typ, int ifindex) {
    int mib[] = {CTL_NET, PF_ROUTE, 0, AF_UNSPEC, typ, ifindex};
    std::vector<byte> b;
    for (int attempt = 0;; attempt++) {
        std::size_t n = 0;
        if (::sysctl(mib, 6, nullptr, &n, nullptr, 0) < 0) return {{}, os::NewSyscallError("sysctl", errnoError(errno))};
        if (n == 0) return {{}, nullptr};
        b.resize(n);
        if (::sysctl(mib, 6, b.data(), &n, nullptr, 0) == 0) {
            b.resize(n);
            return {std::move(b), nullptr};
        }
        // ENOMEM: the table grew in between.
        if (errno != ENOMEM || attempt == 3) return {{}, os::NewSyscallError("sysctl", errnoError(errno))};
    }
}

// Calls f(type, message) for each message of rib until it returns false.
template <typename F>
error forEachMessage(std::span<const byte> rib, F f) {
    while (rib.size() >= 4) {
        // Every message starts with its length, a version and its type.
        uint16 len;
        std::memcpy(&len, rib.data(), sizeof(len));
        if (len < 4 || len > rib.size()) return errors::New("invalid message");
        if (rib[2] == RTM_VERSION && !f(int(rib[3]), rib.first(len))) return nullptr;
        rib = rib.subspan(len);
    }
    return nullptr;
}

// The header H of a message, if it has one.
template <typename H>
std::optional<H> header(std::span<const byte> m) {
    if (m.size() < sizeof(H)) return std::nullopt;
    H h;
    std::memcpy(&h, m.data(), sizeof(h));
    return h;
}

// The sockaddrs after a message's header, by their RTAX_ index; those the
// message doesn't have are empty.
using rtAddrs = std::array<std::span<const byte>, RTAX_MAX>;

rtAddrs parseAddrs(int attrs, std::span<const byte> b) {
    rtAddrs as{};
    for (std::size_t i = 0; i < as.size() && !b.empty(); i++) {
        if (!(attrs & (1 << i))) continue;
        // sa_len, then rounded up to 4; an empty one takes 4 as well.
        std::size_t l = b[0];
        as[i] = b.first(std::min(l, b.size()));
        std::size_t adv = l == 0 ? 4 : (l + 3) & ~std::size_t(3);
        b = b.subspan(std::min(adv, b.size()));
    }
    return as;
}

int familyOf(std::span<const byte> sa) { return sa.size() < 2 ? AF_UNSPEC : int(sa[1]); }

// The address of sa, a sockaddr of family, which may be cut short after its
// last byte that isn't zero, as netmasks are.
template <std::size_t N>
std::array<byte, N> addrBytes(std::span<const byte> sa) {
    constexpr std::size_t off = N == IPv4len ? offsetof(sockaddr_in, sin_addr) : offsetof(sockaddr_in6, sin6_addr);
    std::array<byte, N> a{};
    if (sa.size() > off) std::memcpy(a.data(), sa.data() + off, std::min(N, sa.size() - off));
    return a;
}

// The IP address of sa; empty for another family.
IP ipOf(std::span<const byte> sa) {
    if (familyOf(sa) == AF_INET) {
        auto a = addrBytes<IPv4len>(sa);
        return IPv4(a[0], a[1], a[2], a[3]);
    }
    if (familyOf(sa) == AF_INET6) {
        auto a = addrBytes<IPv6len>(sa);
        // The kernel puts the interface's index into link-local and
        // interface-local addresses (KAME).
        if ((a[0] == 0xfe && (a[1] & 0xc0) == 0x80) || (a[0] == 0xff && ((a[1] & 0x0f) == 1 || (a[1] & 0x0f) == 2)))
            a[2] = a[3] = 0;
        return IP(slice<byte>::of(std::span<const byte>(a)));
    }
    return {};
}

Flags linkFlags(int rawFlags) {
    unsigned f = 0;
    if (rawFlags & IFF_UP) f |= FlagUp;
    if (rawFlags & IFF_RUNNING) f |= FlagRunning;
    if (rawFlags & IFF_BROADCAST) f |= FlagBroadcast;
    if (rawFlags & IFF_LOOPBACK) f |= FlagLoopback;
    if (rawFlags & IFF_POINTOPOINT) f |= FlagPointToPoint;
    if (rawFlags & IFF_MULTICAST) f |= FlagMulticast;
    return Flags(f);
}

}  // namespace

std::pair<std::vector<Interface>, error> interfaceTable(int ifindex) {
    auto [rib, err] = fetchRIB(NET_RT_IFLIST, ifindex);
    if (err) return {{}, err};
    std::vector<Interface> ift;
    error perr = forEachMessage(rib, [&](int type, std::span<const byte> m) {
        if (type != RTM_IFINFO) return true;
        auto h = header<if_msghdr>(m);
        if (!h || (ifindex != 0 && ifindex != int(h->ifm_index))) return true;
        Interface ifi;
        ifi.Index = h->ifm_index;
        ifi.MTU = int(h->ifm_data.ifi_mtu);
        ifi.Flags = linkFlags(h->ifm_flags);
        // A sockaddr_dl: the name, then the hardware address. Messages
        // about a utun interface may be without (https://go.dev/issue/71064).
        std::span<const byte> dl = parseAddrs(h->ifm_addrs, m.subspan(sizeof(if_msghdr)))[RTAX_IFP];
        constexpr std::size_t data = offsetof(sockaddr_dl, sdl_data);
        if (familyOf(dl) == AF_LINK && dl.size() >= data) {
            std::size_t nlen = dl[offsetof(sockaddr_dl, sdl_nlen)], alen = dl[offsetof(sockaddr_dl, sdl_alen)];
            if (data + nlen + alen <= dl.size()) {
                ifi.Name = string(asStringView(dl.subspan(data, nlen)));
                if (alen > 0) ifi.HardwareAddr = HardwareAddr(slice<byte>::of(dl.subspan(data + nlen, alen)));
            }
        }
        ift.push_back(std::move(ifi));
        return ifindex == 0;
    });
    if (perr) return {{}, perr};
    return {ift, nullptr};
}

std::pair<std::vector<ptr<Addr>>, error> interfaceAddrTable(const Interface* ifi) {
    int index = ifi ? ifi->Index : 0;
    auto [rib, err] = fetchRIB(NET_RT_IFLIST, index);
    if (err) return {{}, err};
    std::vector<ptr<Addr>> ifat;
    error perr = forEachMessage(rib, [&](int type, std::span<const byte> m) {
        if (type != RTM_NEWADDR) return true;
        auto h = header<ifa_msghdr>(m);
        if (!h || (index != 0 && index != int(h->ifam_index))) return true;
        rtAddrs as = parseAddrs(h->ifam_addrs, m.subspan(sizeof(ifa_msghdr)));
        IP ip = ipOf(as[RTAX_IFA]);
        if (ip.empty() || !(h->ifam_addrs & RTA_NETMASK)) return true;
        // A netmask has no family of its own.
        IPMask mask;
        if (familyOf(as[RTAX_IFA]) == AF_INET) {
            auto a = addrBytes<IPv4len>(as[RTAX_NETMASK]);
            mask = IPMask(slice<byte>::of(std::span<const byte>(a)));
        } else {
            auto a = addrBytes<IPv6len>(as[RTAX_NETMASK]);
            mask = IPMask(slice<byte>::of(std::span<const byte>(a)));
        }
        ifat.push_back(make_ptr<IPNet>(ip, mask));
        return true;
    });
    if (perr) return {{}, perr};
    return {ifat, nullptr};
}

std::pair<std::vector<ptr<Addr>>, error> Interface::MulticastAddrs() const {
    auto [rib, err] = fetchRIB(NET_RT_IFLIST2, Index);
    if (err) return {{}, err};
    std::vector<ptr<Addr>> ifmat;
    error perr = forEachMessage(rib, [&](int type, std::span<const byte> m) {
        if (type != RTM_NEWMADDR2) return true;
        auto h = header<ifma_msghdr2>(m);
        if (!h || Index != int(h->ifmam_index)) return true;
        IP ip = ipOf(parseAddrs(h->ifmam_addrs, m.subspan(sizeof(ifma_msghdr2)))[RTAX_IFA]);
        if (!ip.empty()) ifmat.push_back(make_ptr<IPAddr>(ip));
        return true;
    });
    if (perr) return {{}, perr};
    return {ifmat, nullptr};
}

namespace {

error setsockoptRaw(netfd& fd, int level, int name, const void* v, socklen_t len) {
    error err;
    if (error cerr = fd.rawControl([&](uintptr s) {
            if (::setsockopt(int(s), level, name, v, len) < 0) err = os::NewSyscallError("setsockopt", errnoError(errno));
        }))
        return cerr;
    return err;
}

// Go's interfaceToIPv4Addr: the first IPv4 address of ifi, by which macOS'
// options name an interface.
std::pair<in_addr, error> interfaceToIPv4Addr(const Interface& ifi) {
    auto [ifat, err] = interfaceAddrTable(&ifi);
    if (err) return {{}, err};
    for (const auto& a : ifat) {
        auto* n = dynamic_cast<const IPNet*>(a.get());
        if (!n) continue;
        IP ip4 = n->IP.To4();
        if (ip4.empty()) continue;
        in_addr in;
        std::memcpy(&in, ip4.data(), IPv4len);
        return {in, nullptr};
    }
    return {{}, errors::New("no such multicast network interface")};
}

}  // namespace

error listenIPv4MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip) {
    ip_mreq mreq{};
    std::memcpy(&mreq.imr_multiaddr, ip.To4().data(), IPv4len);
    if (ifi) {
        auto [in, err] = interfaceToIPv4Addr(*ifi);
        if (err) return os::NewSyscallError("setsockopt", err);
        mreq.imr_interface = in;
        if (error err = setsockoptRaw(fd, IPPROTO_IP, IP_MULTICAST_IF, &in, sizeof(in))) return err;
    }
    unsigned char off = 0;
    if (error err = setsockoptRaw(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &off, sizeof(off))) return err;
    return setsockoptRaw(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
}

error listenIPv6MulticastUDP(netfd& fd, const Interface* ifi, const IP& ip) {
    if (ifi) {
        int v = ifi->Index;
        if (error err = setsockoptRaw(fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &v, sizeof(v))) return err;
    }
    int off = 0;
    if (error err = setsockoptRaw(fd, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &off, sizeof(off))) return err;
    ipv6_mreq mreq{};
    std::memcpy(&mreq.ipv6mr_multiaddr, ip.To16().data(), IPv6len);
    if (ifi) mreq.ipv6mr_interface = unsigned(ifi->Index);
    return setsockoptRaw(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq, sizeof(mreq));
}

}  // namespace gopp::net

#endif  // __APPLE__
