/* TLVs of QMI messages: u8 type, le16 length, value */
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace qmi {

/* The TLVs of a message, by type */
class Tlvs {
  public:
    static Tlvs parse(const uint8_t* data, size_t size);

    void put(uint8_t type, const void* data, size_t size);
    template <typename T>
    void put(uint8_t type, const T& value) {
        put(type, &value, sizeof(value));
    }
    /* Serialized TLVs, by type */
    std::vector<uint8_t> bytes() const;

    const std::vector<uint8_t>* get(uint8_t type) const;
    /* A fixed-size value; false if absent or too short */
    template <typename T>
    bool get(uint8_t type, T& out) const {
        const std::vector<uint8_t>* value = get(type);
        if (!value || value->size() < sizeof(T)) return false;
        memcpy(&out, value->data(), sizeof(T));
        return true;
    }
    /* The whole value as a string (QMI strings at the top level carry no length) */
    std::optional<std::string> string(uint8_t type) const;
    std::string dump() const;

  private:
    std::map<uint8_t, std::vector<uint8_t>> values_;
};

/*
 * Reads the fields of a structured TLV value in order (little endian). Reading
 * past the end yields zeros and makes ok() false, so a parser can read all
 * its fields and check once.
 */
class Reader {
  public:
    explicit Reader(const std::vector<uint8_t>* value) : value_(value), ok_(value != nullptr) {}

    template <typename T>
    T get() {
        T field{};
        if (take(sizeof(T))) memcpy(&field, value_->data() + position_ - sizeof(T), sizeof(T));
        return field;
    }
    std::vector<uint8_t> bytes(size_t count);
    /* An array of bytes with a length prefix of type Length */
    template <typename Length>
    std::vector<uint8_t> array() {
        return bytes(get<Length>());
    }
    std::string string(size_t size);
    bool ok() const { return ok_; }

  private:
    bool take(size_t count);

    const std::vector<uint8_t>* value_;
    size_t position_ = 0;
    bool ok_;
};

}  // namespace qmi
