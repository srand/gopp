// go++'s own tests of net's Windows parts, after Go 1.27.3's
// lookup_windows_test.go (TestLookupLocalPTR's local names) and
// dnsconfig_windows.go: the system's resolver (GetAddrInfoW), the
// adapters' DNS configuration, and the order of lookups. Loopback only:
// Go's tests that compare against nslookup, netsh and getmac need those
// programs and the Internet.
#if defined(_WIN32)

#include <gopp/context.hpp>
#include <gopp/net.hpp>

#include "net/dnsclient.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace gopp;
using namespace gopp::net;

TEST(GoNetWindows, LookupLocalhost) {
    // The system's resolver, which Windows prefers (hostLookupCgo).
    auto [order, conf] = hostLookupOrderFor("localhost");
    EXPECT_EQ(order, hostLookupCgo);
    auto [addrs, err] = LookupHost("localhost");
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(addrs.empty());
    for (auto& a : addrs) {
        EXPECT_TRUE(ParseIP(a.view()).IsLoopback()) << a.view();
    }
}

TEST(GoNetWindows, LookupIPAddrLiteralAndFamily) {
    auto [ips, err] = DefaultResolver->LookupIP(context::Background(), "ip4", "localhost");
    ASSERT_FALSE(err) << err;
    for (auto& ip : ips) EXPECT_FALSE(ip.To4().empty()) << ip.String().view();
    auto [ips2, err2] = DefaultResolver->LookupIPAddr(context::Background(), "127.0.0.1");
    ASSERT_FALSE(err2) << err2;
    ASSERT_EQ(ips2.size(), 1u);
    EXPECT_EQ(ips2[0].IP.String(), "127.0.0.1");
}

TEST(GoNetWindows, PreferGoUsesGoResolver) {
    Resolver r;
    r.PreferGo = true;
    auto [order, conf] = hostLookupOrderFor("localhost", &r);
    EXPECT_EQ(order, hostLookupFilesDNS);
    EXPECT_TRUE(conf);
}

TEST(GoNetWindows, LookupCanceled) {
    auto [ctx, cancel] = context::WithCancel(context::Background());
    cancel();
    auto [addrs, err] = DefaultResolver->LookupHost(ctx, "localhost");
    EXPECT_TRUE(err);
}

TEST(GoNetWindows, AdaptersDNSConfig) {
    // Go's dnsReadConfig on Windows: fixed options, and the servers of the
    // adapters that are up and have a gateway, else defaultNS.
    auto conf = dnsReadAdaptersConfig();
    EXPECT_EQ(conf->ndots, 1);
    EXPECT_EQ(conf->timeout.ns, (5 * time::Second).ns);
    EXPECT_EQ(conf->attempts, 2);
    ASSERT_FALSE(conf->servers.empty());
    for (auto& s : conf->servers) {
        auto [host, port, err] = SplitHostPort(s);
        EXPECT_FALSE(err) << s;
        EXPECT_EQ(port, "53") << s;
        EXPECT_FALSE(ParseIP(host.view()).empty()) << s;
    }
}

TEST(GoNetWindows, HostsFilePath) {
    // hook_windows.go: the system directory's drivers/etc/hosts.
    std::string p = windowsHostsFilePath();
    EXPECT_TRUE(p.ends_with("/Drivers/etc/hosts")) << p;
}

TEST(GoNetWindows, InterfacesHaveLoopback) {
    auto [ift, err] = Interfaces();
    ASSERT_FALSE(err) << err;
    bool loopback = std::any_of(ift.begin(), ift.end(), [](const Interface& i) { return i.Flags & FlagLoopback; });
    EXPECT_TRUE(loopback) << "no loopback interface";
    for (auto& ifi : ift) {
        auto [byIndex, ierr] = InterfaceByIndex(ifi.Index);
        ASSERT_FALSE(ierr) << ierr;
        EXPECT_EQ(byIndex->Name, ifi.Name);
    }
}

#endif  // _WIN32
