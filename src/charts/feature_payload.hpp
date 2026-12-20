// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "serde/binary.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

struct ZSTD_CCtx_s;
struct ZSTD_DCtx_s;

namespace chart::feature_payload {

// Schema 11 may store a record payload as a marker byte, `compressedFlag`
// plus a dictionary number, followed by a magicless zstd frame that records
// the content size. The frame uses one of the fixed dictionaries embedded in
// the program. A new dictionary takes a new number, so older stores remain
// readable. Payloads written by feature_model_codec start with its model
// version, below the flag. They stay uncompressed when compression would not
// save a byte or when they exceed `maxBytes`.
inline constexpr std::uint8_t compressedFlag = 0x80;
inline constexpr std::size_t maxBytes = 64U << 10;

enum class Dictionary : std::uint8_t { s57 = 1, osea = 2 };

// OSEA tiles have their own vocabulary. S-57 and S-101 cells share the other.
Dictionary dictionaryFor(std::string_view sourceType);

inline bool compressed(serde::View stored) { return !stored.empty() && (stored.front() & compressedFlag); }

// Process-wide dictionary state created on first use, for compression and
// for decompression.
std::size_t sharedCompressionBytes();
std::size_t sharedDecompressionBytes();

// Compresses payloads on one thread at a time.
class Compressor {
public:
    Compressor();
    ~Compressor();
    Compressor(const Compressor&) = delete;
    Compressor& operator=(const Compressor&) = delete;

    // The stored form of a payload, valid until the next call. Returns
    // `payload` itself unless the compressed form is smaller.
    serde::View store(serde::View payload, Dictionary dictionary);
    // Heap in use, and the most a compressor can use.
    std::size_t bytes() const;
    static std::size_t maxHeapBytes();
    // Free the context and buffer. The next payload creates them again.
    void release();

private:
    struct Free {
        void operator()(ZSTD_CCtx_s* context) const;
    };
    std::unique_ptr<ZSTD_CCtx_s, Free> context_;
    std::vector<std::uint8_t> output_;
};

// Restores payloads on one thread at a time. The zstd context is created
// for the first compressed payload.
class Decompressor {
public:
    Decompressor();
    ~Decompressor();
    Decompressor(const Decompressor&) = delete;
    Decompressor& operator=(const Decompressor&) = delete;

    // The model payload of a stored payload. A restored payload stays valid
    // until the next call. Throws std::runtime_error for an invalid frame.
    serde::View load(serde::View stored);
    bool active() const { return context_ != nullptr; }
    // The heap of an active decompressor.
    static std::size_t heapBytes();

private:
    struct Free {
        void operator()(ZSTD_DCtx_s* context) const;
    };
    std::unique_ptr<ZSTD_DCtx_s, Free> context_;
    std::vector<std::uint8_t> output_;
};

} // namespace chart::feature_payload
