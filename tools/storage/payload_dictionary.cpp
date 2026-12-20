// Train a fixed payload dictionary for feature schema 11 and evaluate it on
// held-out stores with the frames the writer stores.
//
//   storage-payload-dictionary OUT.zdict TRAIN.sqlite... [-- EVAL.sqlite...]
//   storage-payload-dictionary --evaluate DICTIONARY.zdict EVAL.sqlite...
//
// Training and evaluation read plain payloads, so build their stores with
// schema 10. Compressed rows are skipped and counted.
#include <sqlite3.h>
#define ZDICT_STATIC_LINKING_ONLY
#include <zdict.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Bytes = std::vector<unsigned char>;

// The writer's settings. See src/charts/feature_payload.cpp.
constexpr int level = 2;
constexpr std::size_t dictionaryBytes = 64U << 10, maxPayloadBytes = 64U << 10;
// Balance the sources: at most this many sample bytes from each store.
constexpr std::size_t storeSampleBytes = 24U << 20;

std::size_t checked(std::size_t n) {
    if (ZSTD_isError(n)) throw std::runtime_error(ZSTD_getErrorName(n));
    return n;
}

std::vector<Bytes> payloads(const std::string& path) {
    sqlite3* raw{};
    if (sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        sqlite3_close(raw);
        throw std::runtime_error("cannot open " + path);
    }
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    sqlite3_stmt* statement{};
    if (sqlite3_prepare_v2(raw, "SELECT payload FROM dataset_record WHERE payload IS NOT NULL ORDER BY id", -1,
                           &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error(path + ": " + sqlite3_errmsg(raw));
    }
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> rows(statement, sqlite3_finalize);
    std::vector<Bytes> result;
    std::size_t compressed = 0;
    int status;
    while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
        const auto* data = static_cast<const unsigned char*>(sqlite3_column_blob(statement, 0));
        const auto size = static_cast<std::size_t>(sqlite3_column_bytes(statement, 0));
        if (size && (data[0] & 0x80)) ++compressed;
        else if (size) result.emplace_back(data, data + size);
    }
    if (status != SQLITE_DONE) throw std::runtime_error(path + ": " + sqlite3_errmsg(raw));
    if (compressed) std::fprintf(stderr, "%s: skipped %zu compressed payloads\n", path.c_str(), compressed);
    return result;
}

void evaluate(const std::string& name, const std::vector<Bytes>& rows, const Bytes& dictionary) {
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
    const std::unique_ptr<ZSTD_CDict, decltype(&ZSTD_freeCDict)> prepared(
        ZSTD_createCDict(dictionary.data(), dictionary.size(), level), ZSTD_freeCDict);
    if (!context || !prepared) throw std::runtime_error("cannot create a zstd context");
    checked(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_format, ZSTD_f_zstd1_magicless));
    checked(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 0));
    checked(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_dictIDFlag, 0));
    checked(ZSTD_CCtx_refCDict(context.get(), prepared.get()));
    std::size_t in = 0, out = 0, kept = 0;
    Bytes frame;
    for (const auto& row : rows) {
        in += row.size();
        // The writer keeps payloads that are too small, too large or would
        // not shrink. A stored frame has a leading marker byte.
        std::size_t stored = row.size();
        if (row.size() > 6 && row.size() <= maxPayloadBytes) {
            frame.resize(ZSTD_compressBound(row.size()));
            const auto n = checked(ZSTD_compress2(context.get(), frame.data(), frame.size(), row.data(), row.size()));
            if (n + 1 < row.size()) stored = n + 1;
        }
        kept += stored == row.size();
        out += stored;
    }
    std::printf("%-40s %8zu rows %9.2f MiB -> %9.2f MiB, saved %5.1f%%, %zu kept\n", name.c_str(), rows.size(),
                in / 1048576.0, out / 1048576.0, in ? 100.0 * (1.0 - static_cast<double>(out) / in) : 0.0, kept);
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s OUT.zdict TRAIN.sqlite... [-- EVAL.sqlite...]\n"
                             "       %s --evaluate DICTIONARY.zdict EVAL.sqlite...\n", argv[0], argv[0]);
        return 2;
    }
    if (std::string(argv[1]) == "--evaluate") {
        std::ifstream input(argv[2], std::ios::binary);
        if (!input) throw std::runtime_error(std::string("cannot read ") + argv[2]);
        const Bytes dictionary((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        for (int i = 3; i < argc; ++i) evaluate(argv[i], payloads(argv[i]), dictionary);
        return 0;
    }
    std::vector<std::string> train, held;
    for (int i = 2, evaluating = 0; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--") evaluating = 1;
        else (evaluating ? held : train).push_back(argument);
    }
    Bytes samples;
    std::vector<std::size_t> sizes;
    for (const auto& store : train) {
        std::size_t taken = 0;
        for (const auto& row : payloads(store)) {
            if (row.size() > storeSampleBytes - taken) break;
            samples.insert(samples.end(), row.begin(), row.end());
            sizes.push_back(row.size());
            taken += row.size();
        }
        std::printf("train %s: %zu bytes\n", store.c_str(), taken);
    }
    if (sizes.empty()) throw std::runtime_error("no plain payloads to train on");
    Bytes dictionary(dictionaryBytes);
    ZDICT_fastCover_params_t parameters{};
    parameters.d = 8;
    parameters.steps = 4;
    parameters.nbThreads = 4;
    parameters.zParams.compressionLevel = 3;
    dictionary.resize(checked(ZDICT_optimizeTrainFromBuffer_fastCover(dictionary.data(), dictionary.size(),
        samples.data(), sizes.data(), static_cast<unsigned>(sizes.size()), &parameters)));
    std::printf("dictionary %zu bytes, k=%u d=%u\n", dictionary.size(), parameters.k, parameters.d);
    for (const auto& store : held) evaluate(store, payloads(store), dictionary);
    std::ofstream output(argv[1], std::ios::binary);
    output.write(reinterpret_cast<const char*>(dictionary.data()), static_cast<std::streamsize>(dictionary.size()));
    if (!output) throw std::runtime_error(std::string("cannot write ") + argv[1]);
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
