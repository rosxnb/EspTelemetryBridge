#pragma once
// Allocation-free JSON writer for one-line messages on the serial link. Output is always valid
// JSON or the writer reports !ok() (buffer too small) and the caller drops the line.

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace tb
{

class JsonWriter
{
public:
    JsonWriter(char* buf, size_t cap) : buf_(buf), cap_(cap)
    {
        if (cap_ > 0) buf_[0] = '\0';
    }

    JsonWriter& beginObject(const char* key = nullptr) { return open(key, '{'); }
    JsonWriter& endObject() { return close('}'); }
    JsonWriter& beginArray(const char* key) { return open(key, '['); }
    JsonWriter& endArray() { return close(']'); }

    JsonWriter& str(const char* key, const char* v)
    {
        if (!prefix(key)) return *this;
        quoted(v ? v : "");
        return *this;
    }
    JsonWriter& num(const char* key, long long v)
    {
        if (prefix(key)) printf("%lld", v);
        return *this;
    }
    JsonWriter& unum(const char* key, unsigned long long v)
    {
        if (prefix(key)) printf("%llu", v);
        return *this;
    }
    /// Fixed-point milli value rendered as a decimal number with 3 fraction digits (-1.5 -> -1.500).
    JsonWriter& milli(const char* key, int32_t v)
    {
        if (!prefix(key)) return *this;
        const long long a = v < 0 ? -static_cast<long long>(v) : v;
        printf("%s%lld.%03lld", v < 0 ? "-" : "", a / 1000, a % 1000);
        return *this;
    }
    JsonWriter& boolean(const char* key, bool v)
    {
        if (prefix(key)) put(v ? "true" : "false");
        return *this;
    }
    JsonWriter& null(const char* key)
    {
        if (prefix(key)) put("null");
        return *this;
    }

    bool ok() const { return ok_ && depth_ == 0; }
    size_t size() const { return len_; }
    const char* c_str() const { return buf_; }

private:
    static constexpr int kMaxDepth = 8;

    JsonWriter& open(const char* key, char c)
    {
        if (depth_ >= kMaxDepth) {
            ok_ = false;
            return *this;
        }
        if (!prefix(key)) return *this;
        putc(c);
        first_[depth_++] = true;
        return *this;
    }
    JsonWriter& close(char c)
    {
        if (depth_ == 0) {
            ok_ = false;
            return *this;
        }
        --depth_;
        putc(c);
        return *this;
    }
    // Comma and key handling. Keys are only valid inside objects; callers are trusted to match.
    bool prefix(const char* key)
    {
        if (!ok_) return false;
        if (depth_ > 0) {
            if (!first_[depth_ - 1]) putc(',');
            first_[depth_ - 1] = false;
        }
        if (key != nullptr) {
            quoted(key);
            putc(':');
        }
        return ok_;
    }
    void quoted(const char* s)
    {
        putc('"');
        for (; *s && ok_; ++s) {
            const unsigned char c = static_cast<unsigned char>(*s);
            switch (c) {
                case '"': put("\\\""); break;
                case '\\': put("\\\\"); break;
                case '\n': put("\\n"); break;
                case '\r': put("\\r"); break;
                case '\t': put("\\t"); break;
                default:
                    if (c < 0x20) {
                        printf("\\u%04x", c);
                    } else {
                        putc(static_cast<char>(c));
                    }
            }
        }
        putc('"');
    }
    void putc(char c)
    {
        if (!ok_ || len_ + 1 >= cap_) {
            ok_ = false;
            return;
        }
        buf_[len_++] = c;
        buf_[len_] = '\0';
    }
    void put(const char* s)
    {
        while (*s && ok_) putc(*s++);
    }
    template <typename... A>
    void printf(const char* fmt, A... a)
    {
        if (!ok_) return;
        const int n = std::snprintf(buf_ + len_, cap_ - len_, fmt, a...);
        if (n < 0 || static_cast<size_t>(n) >= cap_ - len_) {
            ok_ = false;
            buf_[len_] = '\0';
            return;
        }
        len_ += static_cast<size_t>(n);
    }

    char* buf_;
    size_t cap_;
    size_t len_ = 0;
    bool ok_ = true;
    int depth_ = 0;
    bool first_[kMaxDepth] = {};
};

}  // namespace tb
