/* TLVs of QMI messages: u8 type, le16 length, value */
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace qmi {

/* The TLVs of a message, by type */
class Tlvs {
  public:
    static Tlvs parse(const uint8_t* p, size_t n);

    void put(uint8_t type, const void* data, size_t n);
    template <typename T>
    void put(uint8_t type, const T& v) {
        put(type, &v, sizeof(v));
    }
    /* Serialized TLVs, in insertion order */
    const std::vector<uint8_t>& bytes() const { return bytes_; }

    bool has(uint8_t type) const { return values_.count(type) != 0; }
    const std::vector<uint8_t>* get(uint8_t type) const;
    /* A fixed-size value; false if absent or too short */
    template <typename T>
    bool get(uint8_t type, T& out) const {
        const std::vector<uint8_t>* v = get(type);
        if (!v || v->size() < sizeof(T)) return false;
        memcpy(&out, v->data(), sizeof(T));
        return true;
    }
    std::string dump() const;

  private:
    std::vector<uint8_t> bytes_;
    std::map<uint8_t, std::vector<uint8_t>> values_;
};

}  // namespace qmi
