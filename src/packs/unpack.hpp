// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "platform/files.hpp"

#include <openssl/evp.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace chart_api::packs {

// Incremental SHA-256.
class Hash {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_;

public:
    Hash();
    void add(const void* data, std::size_t size);
    std::string finish();
};

// Throws unless the name is relative, portable and outside the verification index.
void safePath(std::string_view name);

// Extraction and later verification must check the same set of databases.
inline bool packDatabase(const std::filesystem::path& path) {
    const auto extension = path.extension();
    return extension == ".sqlite" || extension == ".sqlite3";
}

// Releases the page cache behind a volume that is read or written once. The
// cache then holds the extracted files until they are verified. Dropping a
// page also writes it if necessary. A download therefore keeps a longer tail:
// the card never sees a small volume that is deleted soon after.
class VolumeCache {
    const std::filesystem::path path_;
    const std::uint64_t tail_;
    const std::stop_token stop_;
    int file_{-1};
    std::uint64_t position_{}, dropped_{}, requested_{};

public:
    static constexpr std::uint64_t source = 16 << 20, download = 256 << 20;
    VolumeCache(std::filesystem::path file, std::uint64_t tail, std::stop_token stop)
        : path_(std::move(file)), tail_(tail), stop_(std::move(stop)) {}
    ~VolumeCache();
    VolumeCache(const VolumeCache&) = delete;
    VolumeCache& operator=(const VolumeCache&) = delete;
    void advance(std::size_t size);
};

// Extracts the Zstandard frame of a pack into a staging directory. Decoding,
// hashing and file output have one thread each. A slow card therefore holds
// up neither the checksums nor the transfer until the bounded queues fill.
// Independent SQLite files can be inspected concurrently as soon as they
// close, while the page cache still holds them.
class Unpacker {
public:
    using Inspect = std::function<void(const std::filesystem::path&, std::stop_token)>;
    Unpacker(std::filesystem::path root, std::uint64_t bytes, std::uint64_t files, std::stop_token stop,
             std::function<void(std::uint64_t)> progress, Inspect inspect);
    ~Unpacker();
    Unpacker(const Unpacker&) = delete;
    Unpacker& operator=(const Unpacker&) = delete;

    // Read directly into the next compressed block. submit transfers
    // ownership to the decoder, invalidating the writable span.
    std::span<char> input();
    void submit(std::size_t size);
    void check();
    // After finishWrites the tree can be flushed. Always finishInspections
    // before publishing it.
    std::string finishWrites();
    void finishInspections();

private:
    struct Block {
        std::unique_ptr<char[]> data;
        std::size_t size{};
    };
    using Shared = std::shared_ptr<const Block>;
    static std::shared_ptr<Block> allocate(std::size_t capacity);

    // Single producer. The database queue can have multiple consumers.
    template<class Item> class Queue {
        std::mutex mutex_;
        std::condition_variable_any changed_;
        std::deque<Item> items_;
        const std::size_t limit_;
        bool closed_{};

    public:
        explicit Queue(std::size_t limit) : limit_(limit) {}
        bool push(Item item, std::stop_token stop);
        // Empty after close() or a stop request.
        Item pop(std::stop_token stop);
        void close();
    };

    template<class Stage> std::jthread start(Stage stage);
    void decode();
    void hash();
    void write();
    void inspect();

    const std::filesystem::path root_;
    const std::uint64_t bytes_, files_;
    std::stop_token canceled_;
    std::stop_source halt_;
    std::stop_callback<std::function<void()>> relay_;
    std::mutex failureMutex_;
    std::exception_ptr failure_;
    std::shared_ptr<Block> incoming_;
    Queue<Shared> compressed_, hashing_, writing_;
    Queue<std::filesystem::path> complete_;
    std::string digest_;
    std::function<void(std::uint64_t)> progress_;
    Inspect inspect_;
    // The writer creates inspectors. Join it first, including on cancellation.
    std::vector<std::jthread> inspectors_;
    std::vector<std::jthread> stages_;
};

} // namespace chart_api::packs
