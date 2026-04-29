#pragma once
// Bounds-checked little-endian writer/reader. Once an operation would overflow, the object is
// marked failed and every later call is a no-op, so callers check ok() once at the end.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tb
{

class ByteWriter
{
public:
    ByteWriter(uint8_t* buf, size_t cap) : buf_(buf), cap_(cap) {}

    void u8(uint8_t v)
    {
        if (reserve(1)) buf_[pos_++] = v;
    }
    void u16(uint16_t v)
    {
        if (reserve(2)) {
            buf_[pos_++] = static_cast<uint8_t>(v);
            buf_[pos_++] = static_cast<uint8_t>(v >> 8);
        }
    }
    void u32(uint32_t v)
    {
        if (reserve(4)) {
            for (int i = 0; i < 4; ++i) buf_[pos_++] = static_cast<uint8_t>(v >> (8 * i));
        }
    }
    void i8(int8_t v) { u8(static_cast<uint8_t>(v)); }
    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
    void bytes(const uint8_t* src, size_t n)
    {
        if (n == 0) return;
        if (reserve(n)) {
            std::memcpy(buf_ + pos_, src, n);
            pos_ += n;
        }
    }

    size_t size() const { return pos_; }
    bool ok() const { return ok_; }

private:
    bool reserve(size_t n)
    {
        if (!ok_ || cap_ - pos_ < n) {
            ok_ = false;
            return false;
        }
        return true;
    }

    uint8_t* buf_;
    size_t cap_;
    size_t pos_ = 0;
    bool ok_ = true;
};

class ByteReader
{
public:
    ByteReader(const uint8_t* buf, size_t len) : buf_(buf), len_(len) {}

    uint8_t u8()
    {
        if (!take(1)) return 0;
        return buf_[pos_++];
    }
    uint16_t u16()
    {
        if (!take(2)) return 0;
        uint16_t v = static_cast<uint16_t>(buf_[pos_] | (buf_[pos_ + 1] << 8));
        pos_ += 2;
        return v;
    }
    uint32_t u32()
    {
        if (!take(4)) return 0;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(buf_[pos_ + i]) << (8 * i);
        pos_ += 4;
        return v;
    }
    int8_t i8() { return static_cast<int8_t>(u8()); }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    void bytes(uint8_t* dst, size_t n)
    {
        if (n == 0 || !take(n)) return;
        std::memcpy(dst, buf_ + pos_, n);
        pos_ += n;
    }

    size_t remaining() const { return ok_ ? len_ - pos_ : 0; }
    bool ok() const { return ok_; }

private:
    bool take(size_t n)
    {
        if (!ok_ || len_ - pos_ < n) {
            ok_ = false;
            return false;
        }
        return true;
    }

    const uint8_t* buf_;
    size_t len_;
    size_t pos_ = 0;
    bool ok_ = true;
};

}  // namespace tb
