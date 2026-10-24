/*
 * Minimal protobuf (proto2 wire format) writer and reader, enough for the
 * Qualcomm Sensor Core (SSC) client messages.
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace ssc::pb {

enum WireType : uint8_t { VARINT = 0, FIXED64 = 1, LEN = 2, FIXED32 = 5 };

class Writer {
  public:
    void varint(uint32_t field, uint64_t v) {
        tag(field, VARINT);
        raw_varint(v);
    }
    void boolean(uint32_t field, bool v) { varint(field, v ? 1 : 0); }
    void fixed32(uint32_t field, uint32_t v) {
        tag(field, FIXED32);
        raw(&v, 4);
    }
    void fixed64(uint32_t field, uint64_t v) {
        tag(field, FIXED64);
        raw(&v, 8);
    }
    void flt(uint32_t field, float v) {
        uint32_t u;
        memcpy(&u, &v, 4);
        fixed32(field, u);
    }
    void bytes(uint32_t field, std::string_view v) {
        tag(field, LEN);
        raw_varint(v.size());
        buf_.insert(buf_.end(), v.begin(), v.end());
    }
    void message(uint32_t field, const Writer& m) {
        bytes(field, std::string_view(reinterpret_cast<const char*>(m.buf_.data()), m.buf_.size()));
    }
    const std::vector<uint8_t>& data() const { return buf_; }
    std::string_view view() const {
        return std::string_view(reinterpret_cast<const char*>(buf_.data()), buf_.size());
    }

  private:
    void tag(uint32_t field, WireType t) { raw_varint((uint64_t(field) << 3) | t); }
    void raw_varint(uint64_t v) {
        while (v >= 0x80) {
            buf_.push_back(uint8_t(v) | 0x80);
            v >>= 7;
        }
        buf_.push_back(uint8_t(v));
    }
    void raw(const void* p, size_t n) {
        auto b = static_cast<const uint8_t*>(p);
        buf_.insert(buf_.end(), b, b + n);
    }
    std::vector<uint8_t> buf_;
};

/* One field as read from the wire; LEN fields keep a view into the buffer */
struct Field {
    uint32_t number = 0;
    WireType type = VARINT;
    uint64_t u = 0;          /* VARINT, FIXED32, FIXED64 */
    std::string_view bytes;  /* LEN */

    float as_float() const {
        uint32_t v = uint32_t(u);
        float f;
        memcpy(&f, &v, 4);
        return f;
    }
    int64_t as_int() const { return int64_t(u); }
};

class Reader {
  public:
    explicit Reader(std::string_view b) : p_(b.data()), end_(b.data() + b.size()) {}

    /* false at the end of the buffer or on malformed input (then ok() is false) */
    bool next(Field& f) {
        if (p_ >= end_) return false;
        uint64_t key;
        if (!varint(key)) return fail();
        f.number = uint32_t(key >> 3);
        f.type = WireType(key & 7);
        f.bytes = {};
        switch (f.type) {
            case VARINT:
                if (!varint(f.u)) return fail();
                break;
            case FIXED64:
                if (end_ - p_ < 8) return fail();
                memcpy(&f.u, p_, 8);
                p_ += 8;
                break;
            case FIXED32: {
                if (end_ - p_ < 4) return fail();
                uint32_t v;
                memcpy(&v, p_, 4);
                f.u = v;
                p_ += 4;
                break;
            }
            case LEN: {
                uint64_t n;
                if (!varint(n) || uint64_t(end_ - p_) < n) return fail();
                f.bytes = std::string_view(p_, n);
                p_ += n;
                break;
            }
            default:
                return fail();
        }
        return true;
    }
    bool ok() const { return ok_; }

  private:
    bool varint(uint64_t& v) {
        v = 0;
        for (int shift = 0; shift < 64 && p_ < end_; shift += 7) {
            uint8_t b = uint8_t(*p_++);
            v |= uint64_t(b & 0x7f) << shift;
            if (!(b & 0x80)) return true;
        }
        return false;
    }
    bool fail() {
        ok_ = false;
        return false;
    }
    const char* p_;
    const char* end_;
    bool ok_ = true;
};

/*
 * Repeated floats arrive either packed (one LEN field) or as one FIXED32
 * field per element: accept both.
 */
inline void append_floats(const Field& f, std::vector<float>& out) {
    if (f.type == FIXED32) {
        out.push_back(f.as_float());
    } else if (f.type == LEN) {
        for (size_t i = 0; i + 4 <= f.bytes.size(); i += 4) {
            float v;
            memcpy(&v, f.bytes.data() + i, 4);
            out.push_back(v);
        }
    }
}

}  // namespace ssc::pb
