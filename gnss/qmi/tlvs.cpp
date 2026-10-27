#include "tlvs.h"

#include <cstdio>

namespace qmi {

Tlvs Tlvs::parse(const uint8_t* p, size_t n) {
    Tlvs t;
    while (n >= 3) {
        uint8_t type = p[0];
        size_t l = p[1] | (p[2] << 8);
        if (l > n - 3) break;
        t.values_[type].assign(p + 3, p + 3 + l);
        t.bytes_.insert(t.bytes_.end(), p, p + 3 + l);
        p += 3 + l;
        n -= 3 + l;
    }
    return t;
}

void Tlvs::put(uint8_t type, const void* data, size_t n) {
    auto d = static_cast<const uint8_t*>(data);
    bytes_.push_back(type);
    bytes_.push_back(uint8_t(n));
    bytes_.push_back(uint8_t(n >> 8));
    bytes_.insert(bytes_.end(), d, d + n);
    values_[type].assign(d, d + n);
}

const std::vector<uint8_t>* Tlvs::get(uint8_t type) const {
    auto it = values_.find(type);
    return it == values_.end() ? nullptr : &it->second;
}

std::string Tlvs::dump() const {
    std::string s;
    char b[8];
    for (const auto& [type, v] : values_) {
        snprintf(b, sizeof(b), "%02x:", type);
        s += b;
        for (size_t i = 0; i < v.size() && i < 64; i++) {
            snprintf(b, sizeof(b), "%02x", v[i]);
            s += b;
        }
        if (v.size() > 64) s += "...";
        s += " ";
    }
    return s;
}

}  // namespace qmi
