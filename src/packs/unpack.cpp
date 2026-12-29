// Copyright (c) 2026 Mikhail Grushinskiy
#include "platform/long_path.hpp"
#include "packs/unpack.hpp"

#include "downloader/http_fetch.hpp"

#include <zstd.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace chart_api::packs {
namespace chart = ::chart;
namespace {

namespace fs = std::filesystem;
namespace platform = chart::platform;

constexpr std::size_t decodedBlock = 1 << 20;
constexpr std::size_t decodedBlocks = 8;
// Wi-Fi and LTE arrive in bursts, and a card pauses while it erases. Buffer
// about a second of a fast transfer.
constexpr std::size_t compressedBlock = 256 << 10;
constexpr std::size_t compressedBlocks = 32;
constexpr std::uint64_t writebackStep = 8 << 20;
// Leave sub-MiB chart meshes to the kernel. Forcing each file out as it
// closes breaks up writes to adjacent files on the card.
constexpr std::uint64_t smallFile = 1 << 20;
// A write or a cache hint blocks while the queue of a card is full. One call
// for 8 MiB can take a second, so cancellation is checked between pieces.
constexpr std::uint64_t cardStep = 1 << 20;
constexpr std::size_t writeStep = 256 << 10;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// One extracted file. Its writeback starts as it grows and when it closes, so
// the card is busy from the first megabytes on. The kernel would otherwise wait
// until a tenth of the memory is dirty or the data is 30 s old, and then write
// the downloaded volume first, which can still be deleted unwritten.
class OutputFile {
    const std::stop_token stop_;
    int file_{-1};
    std::uint64_t written_{}, started_{};

    void writeBack() {
        while (started_ < written_ && !stop_.stop_requested()) {
            const auto size = std::min(cardStep, written_ - started_);
            // Wait for older pieces instead of filling the queue. The kernel
            // cannot take back what is queued, and deleting the file after a
            // cancellation waits for all of it. This still keeps a card busy.
            if (started_ >= writebackStep) platform::awaitWriteback(file_, started_ - writebackStep, size);
            platform::startWriteback(file_, started_, size);
            started_ += size;
        }
    }

public:
    explicit OutputFile(std::stop_token stop) : stop_(std::move(stop)) {}
    ~OutputFile() { if (file_ >= 0) platform::close(file_); }
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;

    void open(const fs::path& path, [[maybe_unused]] std::uint64_t size) {
        file_ = platform::open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (file_ >= 0) {
#ifdef __linux__
            // Reserve large databases before competing downloads interleave
            // their allocations with each writeback window. Use native fallocate
            // only: emulating it with zero writes would double the card traffic.
            // Unsupported filesystems still use the normal checked write loop.
            if (size >= writebackStep && size <= INT64_MAX)
                (void)::fallocate64(file_, FALLOC_FL_KEEP_SIZE, 0, static_cast<off64_t>(size));
#endif
            written_ = started_ = 0;
            return;
        }
        require(errno != EEXIST, "Duplicate entry");
        throw std::system_error(errno, std::generic_category(), "Create " + path.string());
    }
    void write(const char* data, std::size_t size) {
        while (size) {
            const auto count = platform::write(file_, data, size);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::system_error(count ? errno : EIO, std::generic_category(), "Write pack file");
            data += count;
            size -= static_cast<std::size_t>(count);
            written_ += static_cast<std::uint64_t>(count);
        }
        if (written_ - started_ >= writebackStep) writeBack();
    }
    void close() {
        if (written_ >= smallFile && written_ > started_) writeBack();
        if (platform::close(std::exchange(file_, -1)) != 0)
            throw std::system_error(errno, std::generic_category(), "Close pack file");
    }
};

// Splits the decoded stream into files. A block can end anywhere in a header,
// name or body. Keeps at most one record open. The index stores the original
// headers for readback.
class RecordWriter {
    enum class Phase { magic, header, path, body };

    const fs::path root_;
    const std::stop_token stop_;
    std::ofstream index_;
    OutputFile file_;
    std::string pending_;
    std::string directory_;
    std::size_t needed_{8};
    Phase phase_{Phase::magic};
    std::uint64_t remaining_{}, bytes_, files_;
    const std::function<void(const fs::path&)> written_;
    fs::path current_;

    void complete() {
        file_.close();
        written_(current_);
        phase_ = Phase::header;
        needed_ = 12;
    }
    void header() {
        require(files_ > 0, "Too many files");
        --files_;
        static_assert(std::endian::native == std::endian::little);
        std::uint32_t length{};
        std::memcpy(&length, pending_.data(), 4);
        std::memcpy(&remaining_, pending_.data() + 4, 8);
        require(length && length <= 1024 && remaining_ <= bytes_, "Invalid record size");
        bytes_ -= remaining_;
        needed_ = length;
        phase_ = Phase::path;
    }
    void path() {
        safePath(pending_);
        // Generations share a long directory prefix. Walk only the new
        // suffix instead of probing each missing ancestor from the leaf.
        const auto slash = pending_.rfind('/');
        const auto directory = std::string_view(pending_).substr(0, slash == pending_.npos ? 0 : slash + 1);
        if (directory != directory_) {
            for (auto end = directory.find('/'); end != directory.npos; end = directory.find('/', end + 1)) {
                if (!directory_.starts_with(directory.substr(0, end + 1)))
                    fs::create_directory(platform::extendedPath(root_ / directory.substr(0, end)));
            }
            directory_ = directory;
        }
        current_ = platform::extendedPath(root_ / pending_);
        file_.open(current_, remaining_);
        phase_ = Phase::body;
        if (!remaining_) complete();
    }

public:
    RecordWriter(const fs::path& root, std::uint64_t bytes, std::uint64_t files, std::stop_token stop,
                 std::function<void(const fs::path&)> written)
        : root_(platform::extendedPath(root)), stop_(stop), index_(root_ / ".bbn-index", std::ios::binary),
          file_(std::move(stop)), bytes_(bytes), files_(files), written_(std::move(written)) {
        index_.exceptions(std::ios::failbit | std::ios::badbit);
    }
    // Returns early after a stop request. The caller then drops the tree.
    void accept(std::string_view input, std::uint64_t& written) {
        while (!input.empty() && !stop_.stop_requested()) {
            if (phase_ == Phase::body) {
                const auto size = static_cast<std::size_t>(
                    std::min<std::uint64_t>(remaining_, std::min(input.size(), writeStep)));
                file_.write(input.data(), size);
                written += size;
                input.remove_prefix(size);
                if (!(remaining_ -= size)) complete();
                continue;
            }
            const auto size = std::min(needed_ - pending_.size(), input.size());
            pending_.append(input.substr(0, size));
            input.remove_prefix(size);
            if (pending_.size() != needed_) continue;
            if (phase_ == Phase::magic) {
                require(pending_ == std::string("BBNPAK5\0", 8), "Invalid BBN signature");
                phase_ = Phase::header;
                needed_ = 12;
            } else {
                index_ << pending_;
                if (phase_ == Phase::header) header();
                else path();
            }
            pending_.clear();
        }
    }
    void finish() {
        index_.close();
        require(!bytes_ && !files_ && pending_.empty() && phase_ == Phase::header, "Incomplete or damaged pack");
    }
};

} // namespace

Hash::Hash() : context_(EVP_MD_CTX_new(), EVP_MD_CTX_free) {
    require(context_ && EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) == 1, "SHA-256 init");
}

void Hash::add(const void* data, std::size_t size) {
    require(EVP_DigestUpdate(context_.get(), data, size) == 1, "SHA-256 update");
}

std::string Hash::finish() {
    unsigned char bytes[32];
    require(EVP_DigestFinal_ex(context_.get(), bytes, nullptr) == 1, "SHA-256 finish");
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    for (const auto byte : bytes) {
        text += digits[byte >> 4];
        text += digits[byte & 15];
    }
    return text;
}

void safePath(std::string_view s) {
    require(!s.empty() && s.size() <= 1024 && s.back() != '/', "Invalid path");
    std::string first(s.substr(0,s.find('/')));
    for (auto& c : first) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    require(first != ".bbn-index", "Reserved verification index");
    while (!s.empty()) {
        auto part = s.substr(0,s.find('/'));
        require(!part.empty() && part.size() <= 200 && part.back() != '.' && part.back() != ' ' &&
            part.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.@+ =,-") == part.npos,
            "Unsafe pack filename");
        std::string name(part.substr(0,part.find('.')));
        while (name.ends_with(' ')) name.pop_back();
        for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        require(name != "nul" && name != "prn" && name != "aux" && name != "con" &&
            !(name.size()==4 && (name.starts_with("com") || name.starts_with("lpt")) &&
              name[3]>='0' && name[3]<='9'), "Reserved filename");
        if (s.size()==part.size()) break;
        s.remove_prefix(part.size()+1);
    }
}

VolumeCache::~VolumeCache() {
    if (file_ >= 0) platform::close(file_);
}

void VolumeCache::advance(std::size_t size) {
    position_ += size;
    // Keep sequential reads queued while the card is servicing output.
    // Only hint the next window, never the whole archive or a live download.
    constexpr std::uint64_t window = 2 << 20;
    const bool prefetch = tail_ == source && position_ >= window && position_ + window >= requested_;
    const bool release = position_ >= dropped_ + tail_ + writebackStep;
    if (!prefetch && !release) return;
    // A download creates its file with the first bytes.
    if (file_ < 0) file_ = platform::open(path_, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file_ < 0) return;
    if (prefetch) {
        const auto start = std::max(position_, requested_);
        platform::readAhead(file_, start, window);
        requested_ = start + window;
    }
    if (!release) return;
    // Revisit the previous window once for pages still under writeback.
    // Rescanning the entire prefix on every advance is quadratic on large volumes.
    auto start = dropped_ > writebackStep ? (dropped_ - writebackStep) / cardStep * cardStep : 0;
    dropped_ = position_ - tail_;
    for (; start < dropped_ && !stop_.stop_requested(); start += cardStep)
        platform::dropCache(file_, start, std::min(cardStep, dropped_ - start));
}

std::shared_ptr<Unpacker::Block> Unpacker::allocate(std::size_t capacity) {
    auto block = std::make_shared<Block>();
    block->data = std::make_unique_for_overwrite<char[]>(capacity);
    return block;
}

template<class Item>
bool Unpacker::Queue<Item>::push(Item item, std::stop_token stop) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, stop, [&] { return items_.size() < limit_; }) || stop.stop_requested()) return false;
    items_.push_back(std::move(item));
    changed_.notify_all();
    return true;
}

template<class Item>
Item Unpacker::Queue<Item>::pop(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, stop, [&] { return closed_ || !items_.empty(); }) || stop.stop_requested() ||
        items_.empty()) return {};
    auto item = std::move(items_.front());
    items_.pop_front();
    changed_.notify_all();
    return item;
}

template<class Item>
void Unpacker::Queue<Item>::close() {
    std::lock_guard lock(mutex_);
    closed_ = true;
    changed_.notify_all();
}

Unpacker::Unpacker(fs::path root, std::uint64_t bytes, std::uint64_t files, std::stop_token stop,
                   std::function<void(std::uint64_t)> progress, Inspect inspect)
    : root_(std::move(root)), bytes_(bytes), files_(files), canceled_(stop),
      relay_(stop, [this] { halt_.request_stop(); }),
      compressed_(compressedBlocks), hashing_(decodedBlocks), writing_(decodedBlocks),
      complete_(16), progress_(std::move(progress)), inspect_(std::move(inspect)) {
    try {
        stages_.reserve(3);
        stages_.push_back(start([this] { decode(); }));
        stages_.push_back(start([this] { hash(); }));
        stages_.push_back(start([this] { write(); }));
    } catch (...) {
        halt_.request_stop();
        throw;
    }
}

Unpacker::~Unpacker() {
    // Destroying the threads joins them.
    halt_.request_stop();
}

template<class Stage>
std::jthread Unpacker::start(Stage stage) {
    return std::jthread([this, stage] {
        try {
            stage();
        } catch (...) {
            {
                std::lock_guard lock(failureMutex_);
                if (!failure_) failure_ = std::current_exception();
            }
            halt_.request_stop();
        }
    });
}

void Unpacker::decode() {
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> decoder(ZSTD_createDCtx(), ZSTD_freeDCtx);
    require(decoder && !ZSTD_isError(ZSTD_DCtx_setParameter(decoder.get(), ZSTD_d_windowLogMax, 25)),
            "Cannot create bounded Zstd decoder");
    const auto stop = halt_.get_token();
    auto block = allocate(decodedBlock);
    const auto deliver = [&] {
        if (!hashing_.push(block, stop) || !writing_.push(block, stop)) return false;
        block = allocate(decodedBlock);
        return true;
    };
    std::size_t more = 1;
    while (const auto source = compressed_.pop(stop)) {
        ZSTD_inBuffer input{source->data.get(), source->size, 0};
        for (bool pending = true; pending;) {
            require(more != 0, "Trailing compressed bytes");
            ZSTD_outBuffer output{block->data.get(), decodedBlock, block->size};
            more = ZSTD_decompressStream(decoder.get(), &output, &input);
            require(!ZSTD_isError(more), "Corrupt Zstd frame");
            block->size = output.pos;
            const bool full = output.pos == output.size;
            if (full && !deliver()) return;
            // A full block can leave decoded bytes inside the decoder.
            pending = input.pos < input.size || (full && more);
        }
    }
    if (stop.stop_requested()) return;
    require(!more, "Truncated compressed frame");
    if (block->size && !deliver()) return;
    hashing_.close();
    writing_.close();
}

void Unpacker::hash() {
    Hash digest;
    while (const auto block = hashing_.pop(halt_.get_token())) digest.add(block->data.get(), block->size);
    digest_ = digest.finish();
}

void Unpacker::write() {
    const auto stop = halt_.get_token();
    // One writer keeps output sequential. Each of the four feature shards
    // can have a quick_check in flight, but a single terrain database only
    // needs one worker. Do not queue thousands of unrelated mesh filenames.
    const auto limit = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    inspectors_.reserve(limit);
    RecordWriter records(root_, bytes_, files_, stop, [&](const fs::path& file) {
        if (!packDatabase(file)) return;
        if (inspectors_.size() < limit) inspectors_.push_back(start([this] { inspect(); }));
        complete_.push(file, stop);
    });
    std::uint64_t written{};
    while (const auto block = writing_.pop(stop)) {
        records.accept({block->data.get(), block->size}, written);
        progress_(written);
    }
    if (stop.stop_requested()) return;
    records.finish();
    complete_.close();
}

void Unpacker::inspect() {
    const auto stop = halt_.get_token();
    for (auto file = complete_.pop(stop); !file.empty(); file = complete_.pop(stop)) inspect_(file, stop);
}

std::span<char> Unpacker::input() {
    if (!incoming_) incoming_ = allocate(compressedBlock);
    return {incoming_->data.get(), compressedBlock};
}

void Unpacker::submit(std::size_t size) {
    require(incoming_ && size && size <= compressedBlock, "Invalid compressed block");
    incoming_->size = size;
    if (!compressed_.push(std::exchange(incoming_, {}), halt_.get_token())) check();
}

void Unpacker::check() {
    if (canceled_.stop_requested()) throw chart::DownloadCanceled();
    std::lock_guard lock(failureMutex_);
    if (failure_) std::rethrow_exception(failure_);
}

std::string Unpacker::finishWrites() {
    compressed_.close();
    for (auto& stage : stages_) stage.join();
    check();
    return digest_;
}

void Unpacker::finishInspections() {
    for (auto& worker : inspectors_) worker.join();
    check();
}

} // namespace chart_api::packs
