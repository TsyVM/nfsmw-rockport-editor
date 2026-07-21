#include "core/StringHash.h"
#include <cstdio>
#include <cstring>

namespace nfsmw {

// ─── Jenkins lookup2, seed 0xABCDEF00 ────────────────────────────────────────
// Bob Jenkins lookup2 (1996) with EA's chosen seed. The engine entry point is
// at VA 0x005CC240; the mixing routine is at 0x005CC090. Mix shifts: 13,8,13,
// 12,16,5, 3,10,15 — verified via lookup2("default")==0xEEC2271A in retail exe.

namespace {
void l2mix(uint32_t& a, uint32_t& b, uint32_t& c) noexcept {
    a=(c>>13)^(a-b-c); b=(a<<8)^(b-c-a); c=(b>>13)^(c-a-b);
    a=(c>>12)^(a-b-c); b=(a<<16)^(b-c-a); c=(b>>5)^(c-a-b);
    a=(c>>3)^(a-b-c); b=(a<<10)^(b-c-a); c=(b>>15)^(c-a-b);
}
uint32_t l2rd(const uint8_t* p) noexcept { uint32_t v; std::memcpy(&v,p,4); return v; }
} // namespace

uint32_t Lookup2Hash(std::string_view key) noexcept {
    const auto* d = reinterpret_cast<const uint8_t*>(key.data());
    int len = (int)key.size(), num = 0, i = len;
    uint32_t a = 0x9E3779B9u, b = 0x9E3779B9u, c = 0xABCDEF00u;
    while (i >= 12) {
        a+=l2rd(d+num); b+=l2rd(d+num+4); c+=l2rd(d+num+8);
        l2mix(a,b,c); num+=12; i-=12;
    }
    c += (uint32_t)len;
    switch (i) {
        case 11: c+=(uint32_t)d[10+num]<<24; [[fallthrough]];
        case 10: c+=(uint32_t)d[9+num]<<16;  [[fallthrough]];
        case 9:  c+=(uint32_t)d[8+num]<<8;   [[fallthrough]];
        case 8:  b+=(uint32_t)d[7+num]<<24;  [[fallthrough]];
        case 7:  b+=(uint32_t)d[6+num]<<16;  [[fallthrough]];
        case 6:  b+=(uint32_t)d[5+num]<<8;   [[fallthrough]];
        case 5:  b+=(uint32_t)d[4+num];       [[fallthrough]];
        case 4:  a+=(uint32_t)d[3+num]<<24;  [[fallthrough]];
        case 3:  a+=(uint32_t)d[2+num]<<16;  [[fallthrough]];
        case 2:  a+=(uint32_t)d[1+num]<<8;   [[fallthrough]];
        case 1:  a+=(uint32_t)d[num];         break;
        default: break;
    }
    l2mix(a,b,c);
    return c;
}

// ─── HashResolver ─────────────────────────────────────────────────────────────

HashResolver& HashResolver::Instance() {
    static HashResolver inst;
    return inst;
}

void HashResolver::Register(std::string_view name) {
    if (name.empty()) return;
    table_.emplace(JoaatHash(name), std::string(name));
}

void HashResolver::RegisterHash(uint32_t hash, std::string_view name) {
    if (name.empty()) return;
    table_.emplace(hash, std::string(name));
}

const std::string& HashResolver::Resolve(uint32_t hash) const {
    if (const std::string* s = TryResolve(hash)) return *s;
    // Issue #34: avoid heap-allocating/copying a std::string on every call
    // for unregistered hashes; format into a reusable thread-local buffer.
    static thread_local std::string buf;
    char tmp[16];
    std::snprintf(tmp, sizeof(tmp), "0x%08X", hash);
    buf = tmp;
    return buf;
}

const std::string* HashResolver::TryResolve(uint32_t hash) const {
    auto it = table_.find(hash);
    return it != table_.end() ? &it->second : nullptr;
}

} // namespace nfsmw
