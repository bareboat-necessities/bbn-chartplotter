// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstdint>
#include <cstring>
#include <istream>
#include <limits>
#include <ostream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace serde {
using Buffer = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
[[noreturn]] inline void invalid() { throw std::runtime_error("Invalid or truncated binary data"); }

inline std::size_t checkedBytes(std::uint64_t n, std::size_t width, std::size_t limit) {
    if (!width || n > limit / width) invalid();
    return static_cast<std::size_t>(n) * width;
}

template<class T>
concept Scalar = (std::unsigned_integral<T> && !std::same_as<T, bool>) ||
                 std::same_as<T, float> || std::same_as<T, double>;

template<Scalar T>
auto littleBytes(T value) {
    static_assert(std::endian::native == std::endian::little || std::endian::native == std::endian::big);
    auto data = std::bit_cast<std::array<std::uint8_t, sizeof(T)>>(value);
    if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(data);
    return data;
}

template<Scalar T>
void append(Buffer& out, T value) {
    const auto bytes = littleBytes(value);
    out.insert(out.end(), bytes.begin(), bytes.end());
}

template<Scalar T>
bool readLittle(View& input, T& value) {
    if (input.size() < sizeof(T)) return false;
    std::array<std::uint8_t, sizeof(T)> data;
    std::memcpy(data.data(), input.data(), sizeof(T));
    if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(data);
    value = std::bit_cast<T>(data);
    input = input.subspan(sizeof(T));
    return true;
}

class Writer {
public:
    explicit Writer(std::size_t limit) : limit_(limit) {}
    // Empties the writer and bounds it at `limit` bytes, allocated now, so
    // it does not reallocate while it is written.
    void reset(std::size_t limit) {
        data_.clear();
        limit_ = limit;
        data_.reserve(limit);
    }
    void raw(View v) {
        if (v.size() > limit_ - data_.size()) invalid();
        if (!v.empty()) data_.insert(data_.end(), v.begin(), v.end());
    }
    void byte(std::uint8_t v) {
        if (data_.size() == limit_) invalid();
        data_.push_back(v);
    }
    template<Scalar T> void fixed(T value) { raw(littleBytes(value)); }
    void count(std::uint64_t v) {
        while (v >= 128) {
            byte(static_cast<std::uint8_t>(v) | 128);
            v >>= 7;
        }
        byte(static_cast<std::uint8_t>(v));
    }
    void integer(std::int64_t v) { count((static_cast<std::uint64_t>(v) << 1) ^ (0ULL - (v < 0))); }
    void bytes(View v) { count(v.size()); raw(v); }
    void text(std::string_view v) { bytes({reinterpret_cast<const std::uint8_t*>(v.data()), v.size()}); }
    const Buffer& data() const { return data_; }
    void clear() { data_.clear(); }
    Buffer take() && { return std::move(data_); }
private:
    std::size_t limit_;
    Buffer data_;
};

// All borrowed spans and strings are invalidated when the caller releases
// or modifies the source buffer. No allocation depends on a wire count.
class Reader {
public:
    explicit Reader(View v) : left_(v) {}
    View remaining() const { return left_; }
    View take(std::uint64_t n) {
        if (n > left_.size()) invalid();
        auto v = left_.first(static_cast<std::size_t>(n));
        left_ = left_.subspan(v.size());
        return v;
    }
    std::uint8_t byte() { return take(1).front(); }
    template<Scalar T> T fixed() {
        T v;
        if (!readLittle(left_, v)) invalid();
        return v;
    }
    std::uint64_t count() {
        std::uint64_t v{};
        for (unsigned shift = 0; shift <= 63; shift += 7) {
            const auto part = byte();
            if (shift == 63 && part > 1) invalid();
            v |= static_cast<std::uint64_t>(part & 127) << shift;
            if (!(part & 128)) {
                if (shift && !part) invalid();
                return v;
            }
        }
        invalid();
    }
    std::int64_t integer() {
        const auto v = count();
        return std::bit_cast<std::int64_t>((v >> 1) ^ (std::uint64_t{} - (v & 1)));
    }
    View bytes() { return take(count()); }
    std::string_view text() {
        const auto v = bytes();
        return {reinterpret_cast<const char*>(v.data()), v.size()};
    }
    void finish() const { if (!left_.empty()) invalid(); }
private:
    View left_;
};

// A stream may be a slice of a larger file. End checks apply to the slice.
// Transfer using caller-owned buffers, even when the slice is very large.
class StreamReader {
public:
    StreamReader(std::istream& in, std::size_t size) : in_(in), left_(size) {}
    void read(std::span<std::uint8_t> out) {
        if (out.size() > left_) invalid();
        while (!out.empty()) {
            auto n = std::min<std::size_t>(65536, out.size());
            if (!in_.read(reinterpret_cast<char*>(out.data()), n)) invalid();
            left_ -= n;
            out = out.subspan(n);
        }
    }
    void finish() const { if (left_) invalid(); }
private:
    std::istream& in_;
    std::size_t left_;
};

inline void write(std::ostream& out, View bytes) {
    while (!bytes.empty()) {
        const auto n = std::min<std::size_t>(65536, bytes.size());
        if (!out.write(reinterpret_cast<const char*>(bytes.data()), n)) throw std::runtime_error("Binary write failed");
        bytes = bytes.subspan(n);
    }
}
} // namespace serde
