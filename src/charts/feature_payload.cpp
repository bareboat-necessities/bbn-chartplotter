// Copyright (c) 2026 Mikhail Grushinskiy
#include "charts/feature_payload.hpp"

// Magicless frames and dictionaries by reference are part of the stable
// frame format but of the experimental zstd API.
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#include <zstd_errors.h>

#include "feature_payload_dictionaries.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <span>
#include <stdexcept>
#include <string>

namespace chart::feature_payload {
namespace {

// Level 2 keeps the dictionary state and contexts small. Level 3 saves
// about 0.6% more of NOAA payloads with almost three times the state.
constexpr int level = 2;

constexpr std::array<std::span<const unsigned char>, 2> dictionaries{
    std::span<const unsigned char>(s57Dictionary), std::span<const unsigned char>(oseaDictionary)};

std::size_t index(Dictionary dictionary) {
    const auto number = static_cast<std::size_t>(dictionary);
    if (number < 1 || number > dictionaries.size()) throw std::invalid_argument("Unknown feature payload dictionary");
    return number - 1;
}

[[noreturn]] void invalidFrame() {
    throw std::runtime_error("Invalid compressed chart dataset model payload");
}

std::size_t checked(std::size_t result, const char* action) {
    if (ZSTD_isError(result)) throw std::runtime_error(std::string(action) + ": " + ZSTD_getErrorName(result));
    return result;
}

ZSTD_compressionParameters parameters(std::size_t dictionarySize) {
    return ZSTD_getCParams(level, ZSTD_CONTENTSIZE_UNKNOWN, dictionarySize);
}

struct FreeCDict {
    void operator()(ZSTD_CDict* dictionary) const { ZSTD_freeCDict(dictionary); }
};
struct FreeDDict {
    void operator()(ZSTD_DDict* dictionary) const { ZSTD_freeDDict(dictionary); }
};

// Shared read-only by every context of the process, created on first use.
const ZSTD_CDict* compressionDictionary(Dictionary dictionary) {
    static const auto shared = [] {
        std::array<std::unique_ptr<ZSTD_CDict, FreeCDict>, dictionaries.size()> result;
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i].reset(ZSTD_createCDict_byReference(dictionaries[i].data(), dictionaries[i].size(), level));
            if (!result[i]) throw std::bad_alloc();
        }
        return result;
    }();
    return shared[index(dictionary)].get();
}

const ZSTD_DDict* decompressionDictionary(Dictionary dictionary) {
    static const auto shared = [] {
        std::array<std::unique_ptr<ZSTD_DDict, FreeDDict>, dictionaries.size()> result;
        for (std::size_t i = 0; i < result.size(); ++i) {
            result[i].reset(ZSTD_createDDict_byReference(dictionaries[i].data(), dictionaries[i].size()));
            if (!result[i]) throw std::bad_alloc();
        }
        return result;
    }();
    return shared[index(dictionary)].get();
}

} // namespace

Dictionary dictionaryFor(std::string_view sourceType) {
    return sourceType.starts_with("osea:") ? Dictionary::osea : Dictionary::s57;
}

std::size_t sharedCompressionBytes() {
    std::size_t bytes = 0;
    for (const auto& dictionary : dictionaries)
        bytes += ZSTD_estimateCDictSize_advanced(dictionary.size(), parameters(dictionary.size()), ZSTD_dlm_byRef);
    return bytes;
}

std::size_t sharedDecompressionBytes() {
    std::size_t bytes = 0;
    for (const auto& dictionary : dictionaries) bytes += ZSTD_estimateDDictSize(dictionary.size(), ZSTD_dlm_byRef);
    return bytes;
}

void Compressor::Free::operator()(ZSTD_CCtx_s* context) const { ZSTD_freeCCtx(context); }
void Decompressor::Free::operator()(ZSTD_DCtx_s* context) const { ZSTD_freeDCtx(context); }

Compressor::Compressor() = default;
Compressor::~Compressor() = default;
Decompressor::Decompressor() = default;
Decompressor::~Decompressor() = default;

serde::View Compressor::store(serde::View payload, Dictionary dictionary) {
    // The smallest frame takes five bytes after the marker.
    if (payload.size() <= 6 || payload.size() > maxBytes || compressed(payload)) return payload;
    if (!context_) {
        context_.reset(ZSTD_createCCtx());
        if (!context_) throw std::bad_alloc();
        constexpr const char* action = "Configure chart payload compression";
        checked(ZSTD_CCtx_setParameter(context_.get(), ZSTD_c_format, ZSTD_f_zstd1_magicless), action);
        checked(ZSTD_CCtx_setParameter(context_.get(), ZSTD_c_contentSizeFlag, 1), action);
        checked(ZSTD_CCtx_setParameter(context_.get(), ZSTD_c_checksumFlag, 0), action);
        checked(ZSTD_CCtx_setParameter(context_.get(), ZSTD_c_dictIDFlag, 0), action);
    }
    checked(ZSTD_CCtx_refCDict(context_.get(), compressionDictionary(dictionary)), "Select chart payload dictionary");
    // Stop once the frame is no smaller than the payload.
    output_.resize(payload.size());
    const auto size = ZSTD_compress2(context_.get(), output_.data() + 1, output_.size() - 1, payload.data(),
                                     payload.size());
    if (ZSTD_isError(size)) {
        // Keep the parameters and dictionary for the next payload.
        ZSTD_CCtx_reset(context_.get(), ZSTD_reset_session_only);
        if (ZSTD_getErrorCode(size) == ZSTD_error_dstSize_tooSmall) return payload;
        checked(size, "Compress chart payload");
    }
    if (size + 1 >= payload.size()) return payload;
    output_[0] = static_cast<std::uint8_t>(compressedFlag | static_cast<std::uint8_t>(dictionary));
    return {output_.data(), size + 1};
}

std::size_t Compressor::bytes() const {
    return output_.capacity() + (context_ ? ZSTD_sizeof_CCtx(context_.get()) : 0);
}

void Compressor::release() {
    context_.reset();
    std::vector<std::uint8_t>{}.swap(output_);
}

std::size_t Compressor::maxHeapBytes() {
    std::size_t context = 0;
    for (const auto& dictionary : dictionaries) {
        const auto cParameters = ZSTD_getCParams(level, maxBytes, dictionary.size());
        context = std::max(context, ZSTD_estimateCCtxSize_usingCParams(cParameters));
    }
    return context + maxBytes;
}

serde::View Decompressor::load(serde::View stored) {
    if (!compressed(stored)) return stored;
    const auto number = stored.front() & ~compressedFlag;
    if (number < 1 || number > static_cast<int>(dictionaries.size())) invalidFrame();
    const auto frame = stored.subspan(1);
    ZSTD_frameHeader header{};
    if (ZSTD_getFrameHeader_advanced(&header, frame.data(), frame.size(), ZSTD_f_zstd1_magicless) != 0 ||
        header.frameType != ZSTD_frame || header.frameContentSize == ZSTD_CONTENTSIZE_UNKNOWN ||
        header.frameContentSize == 0 || header.frameContentSize > maxBytes || header.dictID != 0 ||
        header.checksumFlag) invalidFrame();
    // The stored span holds exactly one frame: its header, then blocks up to the last one.
    for (std::size_t end = header.headerSize, last = 0; !last;) {
        if (frame.size() - end < 3) invalidFrame();
        const auto block = static_cast<std::uint32_t>(frame[end]) | static_cast<std::uint32_t>(frame[end + 1]) << 8 |
                           static_cast<std::uint32_t>(frame[end + 2]) << 16;
        const auto type = (block >> 1) & 3;
        if (type == 3) invalidFrame();
        const std::size_t span = type == 1 ? 1 : block >> 3;
        end += 3;
        if (span > frame.size() - end) invalidFrame();
        end += span;
        last = block & 1;
        if (last && end != frame.size()) invalidFrame();
    }
    if (!context_) {
        context_.reset(ZSTD_createDCtx());
        if (!context_) throw std::bad_alloc();
        checked(ZSTD_DCtx_setParameter(context_.get(), ZSTD_d_format, ZSTD_f_zstd1_magicless),
                "Configure chart payload decompression");
        output_.reserve(maxBytes);
    }
    const auto size = static_cast<std::size_t>(header.frameContentSize);
    output_.resize(size);
    if (ZSTD_isError(ZSTD_DCtx_refDDict(context_.get(), decompressionDictionary(static_cast<Dictionary>(number)))))
        invalidFrame();
    const auto restored = ZSTD_decompressDCtx(context_.get(), output_.data(), size, frame.data(), frame.size());
    // A payload is never compressed again, so a restored one never looks compressed.
    if (ZSTD_isError(restored) || restored != size || compressed(output_)) invalidFrame();
    return output_;
}

std::size_t Decompressor::heapBytes() {
    return ZSTD_estimateDCtxSize() + maxBytes;
}

} // namespace chart::feature_payload
