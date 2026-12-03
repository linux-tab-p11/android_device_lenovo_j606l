#include "tlvs.h"

#include <android-base/stringprintf.h>

namespace qmi {

Tlvs Tlvs::parse(const uint8_t* data, size_t size) {
    Tlvs tlvs;
    while (size >= 3) {
        uint8_t type = data[0];
        size_t length = data[1] | (data[2] << 8);
        if (length > size - 3) break;
        tlvs.values_[type].assign(data + 3, data + 3 + length);
        data += 3 + length;
        size -= 3 + length;
    }
    return tlvs;
}

void Tlvs::put(uint8_t type, const void* data, size_t size) {
    auto bytes = static_cast<const uint8_t*>(data);
    values_[type].assign(bytes, bytes + size);
}

std::vector<uint8_t> Tlvs::bytes() const {
    std::vector<uint8_t> bytes;
    for (const auto& [type, value] : values_) {
        bytes.push_back(type);
        bytes.push_back(uint8_t(value.size()));
        bytes.push_back(uint8_t(value.size() >> 8));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    return bytes;
}

const std::vector<uint8_t>* Tlvs::get(uint8_t type) const {
    auto it = values_.find(type);
    return it == values_.end() ? nullptr : &it->second;
}

std::optional<std::string> Tlvs::string(uint8_t type) const {
    const std::vector<uint8_t>* value = get(type);
    if (!value) return std::nullopt;
    return std::string(value->begin(), value->end());
}

std::string Tlvs::dump() const {
    std::string text;
    for (const auto& [type, value] : values_) {
        android::base::StringAppendF(&text, "%02x:", type);
        for (uint8_t byte : value) android::base::StringAppendF(&text, "%02x", byte);
        text += ' ';
    }
    return text;
}

bool Reader::take(size_t count) {
    if (!ok_ || value_->size() - position_ < count) {
        ok_ = false;
        return false;
    }
    position_ += count;
    return true;
}

std::vector<uint8_t> Reader::bytes(size_t count) {
    if (!take(count)) return {};
    auto end = value_->begin() + position_;
    return std::vector<uint8_t>(end - count, end);
}

std::string Reader::string(size_t size) {
    std::vector<uint8_t> characters = bytes(size);
    return std::string(characters.begin(), characters.end());
}

}  // namespace qmi
