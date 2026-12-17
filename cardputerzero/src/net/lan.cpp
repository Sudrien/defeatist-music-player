/* SPDX-License-Identifier: MIT */
#include "lan.h"

#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

extern "C" {
#include "lanpeer.h"
}

namespace net {

static bool bytes_of(const sockaddr_storage& a, uint8_t out[16], bool& v4) {
    if (a.ss_family == AF_INET) {
        std::memcpy(out, &reinterpret_cast<const sockaddr_in&>(a).sin_addr, 4);
        v4 = true;
        return true;
    }
    if (a.ss_family != AF_INET6) return false;
    const auto* b = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6&>(a).sin6_addr);
    const uint8_t* m = lanpeer_v4_mapped(b);
    v4 = m != nullptr;
    std::memcpy(out, m ? m : b, m ? 4 : 16);
    return true;
}

bool peer_on_link(int fd) {
    sockaddr_storage l{}, p{};
    socklen_t ln = sizeof l, pn = sizeof p;
    uint8_t mine[16], peer[16];
    bool l4 = false, p4 = false;
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&l), &ln) != 0 || getpeername(fd, reinterpret_cast<sockaddr*>(&p), &pn) != 0) return false;
    if (!bytes_of(l, mine, l4) || !bytes_of(p, peer, p4) || l4 != p4) return false;

    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return false;
    std::string name;
    bool ok = false;
    uint8_t own[16][16];
    int n = 0;
    const auto v6 = [](const ifaddrs* i) { return reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in6*>(i->ifa_addr)->sin6_addr); };
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || (i->ifa_flags & IFF_POINTOPOINT)) continue;
        if (l4 && i->ifa_addr->sa_family == AF_INET && i->ifa_netmask) {
            const auto* a = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr);
            const auto* m = reinterpret_cast<const uint8_t*>(&reinterpret_cast<const sockaddr_in*>(i->ifa_netmask)->sin_addr);
            /* The loopback interface has all of 127, and one address. */
            if (std::memcmp(a, mine, 4) == 0 || ((i->ifa_flags & IFF_LOOPBACK) && mine[0] == 127)) ok = ok || lanpeer_v4_on_link(peer, a, m);
        } else if (!l4 && i->ifa_addr->sa_family == AF_INET6 && std::memcmp(v6(i), mine, 16) == 0) {
            name = i->ifa_name;
        }
    }
    if (!l4 && !name.empty()) {
        for (const ifaddrs* i = all; i && n < 16; i = i->ifa_next) {
            if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET6 && name == i->ifa_name) std::memcpy(own[n++], v6(i), 16);
        }
        ok = std::memcmp(peer, mine, 16) == 0 || lanpeer_v6_on_link(peer, own, n);
    }
    freeifaddrs(all);
    return ok;
}

std::string own_address() {
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return "";
    std::string at;
    int best = 0;
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT))) continue;
        const std::string name = i->ifa_name;
        /* A network's, before one that a container made here. */
        const int good = name.rfind("wl", 0) == 0 ? 3 : name.rfind("e", 0) == 0 || name.rfind("usb", 0) == 0 ? 2 : 1;
        if (good <= best) continue;
        char b[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr, b, sizeof b);
        at = b;
        best = good;
    }
    freeifaddrs(all);
    return at;
}

} // namespace net
