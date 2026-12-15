// Evaluate independently addressable Zstd frames, with and without a
// dictionary. Train on disjoint rows and count the dictionary once.
#include <sqlite3.h>
#include <zdict.h>
#include <zstd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using Bytes = std::vector<unsigned char>;
using Clock = std::chrono::steady_clock;

std::size_t checked(std::size_t n) {
    if (ZSTD_isError(n)) throw std::runtime_error(ZSTD_getErrorName(n));
    return n;
}

void measure(const std::vector<Bytes>& data, const Bytes& dict, std::size_t threshold) {
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> encoder(ZSTD_createCCtx(), ZSTD_freeCCtx);
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> decoder(ZSTD_createDCtx(), ZSTD_freeDCtx);
    checked(ZSTD_CCtx_setParameter(encoder.get(), ZSTD_c_compressionLevel, 1));
    checked(ZSTD_CCtx_loadDictionary(encoder.get(), dict.data(), dict.size()));
    checked(ZSTD_DCtx_loadDictionary(decoder.get(), dict.data(), dict.size()));
    std::vector<Bytes> frames(data.size());
    std::size_t size{}, saved{}, maxOutput{}, maxFrame{};
    std::vector<std::size_t> ids;
    const auto start = Clock::now();
    for (std::size_t i = 0; i != data.size(); ++i) {
        const auto& row = data[i];
        size += row.size();
        if (row.size() < threshold) continue;
        auto& frame = frames[i];
        frame.resize(ZSTD_compressBound(row.size()));
        maxOutput = std::max(maxOutput, frame.size());
        const auto n = checked(ZSTD_compress2(encoder.get(), frame.data(), frame.size(), row.data(), row.size()));
        if (n + 8 >= row.size()) continue;
        saved += row.size() - n - 1;
        frame.resize(n);
        maxFrame = std::max(maxFrame, row.size());
        ids.push_back(i);
    }
    const auto encode = std::chrono::duration<double>(Clock::now() - start).count();
    Bytes buffer(maxFrame);
    const auto decode = [&](std::size_t i) {
        const auto n = checked(ZSTD_decompressDCtx(decoder.get(), buffer.data(), buffer.size(),
                                                   frames[i].data(), frames[i].size()));
        if (n != data[i].size() || std::memcmp(buffer.data(), data[i].data(), n)) throw std::runtime_error("decode");
    };
    const auto t = Clock::now();
    for (auto i : ids) decode(i);
    const auto seconds = std::chrono::duration<double>(Clock::now() - t).count();
    std::shuffle(ids.begin(), ids.end(), std::mt19937(42));
    std::vector<double> latency;
    for (auto i : ids) {
        const auto begin = Clock::now();
        decode(i);
        latency.push_back(std::chrono::duration<double, std::micro>(Clock::now() - begin).count());
    }
    std::ranges::sort(latency);
    std::cout << "{\"threshold\":" << threshold << ",\"dict\":" << dict.size() << ",\"input\":" << size
              << ",\"stored\":" << size - saved + dict.size() << ",\"compressed\":" << ids.size()
              << ",\"encode_s\":" << encode << ",\"decode_s\":" << seconds
              << ",\"random_p95_us\":" << (latency.empty() ? 0 : latency[latency.size()*95/100])
              << ",\"encoder_bytes\":" << ZSTD_sizeof_CCtx(encoder.get()) + maxOutput
              << ",\"decoder_bytes\":" << ZSTD_sizeof_DCtx(decoder.get()) + maxFrame << "}\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::vector<Bytes> data;
    std::vector<std::size_t> lengths;
    Bytes training;
    for (int j = 1; j < argc; ++j) {
        sqlite3* db{};
        if (sqlite3_open_v2(argv[j], &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) return 3;
        sqlite3_stmt* row{};
        if (sqlite3_prepare_v2(db, "SELECT id,payload FROM dataset_record WHERE payload IS NOT NULL ORDER BY id",
                               -1, &row, nullptr) != SQLITE_OK) return 4;
        int status;
        while ((status = sqlite3_step(row)) == SQLITE_ROW) {
            const auto* p = static_cast<const unsigned char*>(sqlite3_column_blob(row, 1));
            const auto n = sqlite3_column_bytes(row, 1);
            if (sqlite3_column_int64(row, 0) % 8) data.emplace_back(p, p + n);
            else {
                lengths.push_back(n);
                training.insert(training.end(), p, p + n);
            }
        }
        if (status != SQLITE_DONE) return 5;
        sqlite3_finalize(row);
        sqlite3_close(db);
    }
    Bytes dict(16384);
    dict.resize(checked(ZDICT_trainFromBuffer(dict.data(), dict.size(), training.data(), lengths.data(),
                                             lengths.size())));
    for (int run = 0; run < 3; ++run) {
        for (auto cutoff : {128, 512, 4096}) {
            measure(data, {}, cutoff);
            measure(data, dict, cutoff);
        }
    }
}
