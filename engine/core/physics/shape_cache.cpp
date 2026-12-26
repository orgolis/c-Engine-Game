#include "shape_cache.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <utility>

namespace schizo::physics {
namespace fs = std::filesystem;
namespace {

constexpr const char* kKept = ".shape";
constexpr const char* kHalf = ".shape_tmp";

struct Header {
    char     magic[8] = {'G', 'W', 'S', 'S', 'H', 'A', 'P', '1'};
    uint64_t version = 0;
    uint64_t key[2] = {};
    uint64_t size = 0;       // of what follows
    uint64_t sum[2] = {};    // over it
};
static_assert(sizeof(Header) == 56);

Header header_for(const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents) {
    ContentHash sum;
    sum.add(contents.data(), contents.size());
    Header h;
    h.version = version;
    h.key[0] = key.a;
    h.key[1] = key.b;
    h.size = contents.size();
    h.sum[0] = sum.a;
    h.sum[1] = sum.b;
    return h;
}

// Two editors may write the same shape at the same moment.
std::string own_ending() {
    static const uint64_t process = (static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^
                                    static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    static std::atomic<uint32_t> count{0};
    return "." + std::to_string(process) + "_" + std::to_string(++count) + kHalf;
}

}  // namespace

void ShapeCache::use(fs::path folder, uint64_t max_bytes) {
    std::lock_guard<std::mutex> lk(m_);
    folder_ = std::move(folder);
    max_bytes_ = max_bytes;
    counted_ = false;
}

bool ShapeCache::on() const {
    std::lock_guard<std::mutex> lk(m_);
    return !folder_.empty();
}

ShapeCache::Counts ShapeCache::counts() const {
    std::lock_guard<std::mutex> lk(m_);
    return counts_;
}

fs::path ShapeCache::file_of(const fs::path& folder, ContentHash key, uint64_t version) const {
    key.value(version);
    char name[40];
    std::snprintf(name, sizeof name, "%016llx%016llx", static_cast<unsigned long long>(key.a), static_cast<unsigned long long>(key.b));
    return folder / (std::string(name) + kKept);
}

std::vector<unsigned char> ShapeCache::load(const ContentHash& key, uint64_t version) {
    fs::path folder;
    { std::lock_guard<std::mutex> lk(m_); folder = folder_; }
    if (folder.empty()) return {};
    const fs::path file = file_of(folder, key, version);
    std::vector<unsigned char> contents;
    bool good = false;
    {
        std::ifstream f(file, std::ios::binary | std::ios::ate);
        if (!f) return {};
        const std::streamoff size = f.tellg();
        Header h;
        f.seekg(0);
        // The room for the contents is asked for by what is there, not by what the file says.
        if (size > static_cast<std::streamoff>(sizeof h) && f.read(reinterpret_cast<char*>(&h), sizeof h) &&
            h.size == static_cast<uint64_t>(size) - sizeof h) {
            contents.resize(static_cast<size_t>(h.size));
            if (f.read(reinterpret_cast<char*>(contents.data()), static_cast<std::streamsize>(contents.size()))) {
                const Header want = header_for(key, version, contents);
                good = std::memcmp(&h, &want, sizeof h) == 0;
            }
        }
    }
    std::error_code ec;
    if (good) fs::last_write_time(file, fs::file_time_type::clock::now(), ec);   // used: it is not the next to go
    else {
        spdlog::warn("[physics] a kept collision shape is damaged or not one of ours; it is made again");
        contents.clear();
    }
    std::lock_guard<std::mutex> lk(m_);
    ++(good ? counts_.found : counts_.refused);
    return contents;
}

void ShapeCache::save(const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents) {
    const uint64_t bytes = sizeof(Header) + contents.size();
    fs::path folder;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (folder_.empty() || contents.empty() || bytes > max_bytes_) return;
        folder = folder_;
    }
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = file_of(folder, key, version);
    fs::path half = file;
    half += own_ending();
    const Header h = header_for(key, version, contents);
    bool written = false;
    {
        std::ofstream f(half, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(&h), sizeof h);
        f.write(reinterpret_cast<const char*>(contents.data()), static_cast<std::streamsize>(contents.size()));
        f.close();
        written = !f.fail();
    }
    if (written) {
        fs::rename(half, file, ec);
        written = !ec;
    }
    if (!written) {      // a full disk, a folder one may not write to: the shape is there all the same
        fs::remove(half, ec);
        static std::atomic<bool> said{false};
        if (!said.exchange(true)) spdlog::warn("[physics] a collision shape could not be kept on disk; it will be made again at the next start");
        return;
    }
    std::lock_guard<std::mutex> lk(m_);
    ++counts_.written;
    bytes_ += bytes;
    if (folder == folder_ && (!counted_ || bytes_ > max_bytes_)) make_room();
}

void ShapeCache::make_room() {
    struct File { fs::path path; fs::file_time_type used; uint64_t bytes; };
    std::vector<File> files;
    std::error_code ec;
    bytes_ = 0;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const fs::path& p = it->path();
        const bool kept = p.extension() == kKept, half = p.extension() == kHalf;
        if (!kept && !half) continue;      // not ours
        const File f{p, it->last_write_time(one), it->file_size(one)};
        if (one) continue;
        if (half) {                        // left by somebody who went down while writing
            if (now - f.used > std::chrono::hours(1)) fs::remove(p, one);
            continue;
        }
        bytes_ += f.bytes;
        files.push_back(f);
    }
    counted_ = true;
    if (bytes_ <= max_bytes_) return;
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
    // A little more than has to go, so the next one does not count them all again. Never the newest.
    for (size_t i = 0; i + 1 < files.size() && bytes_ > max_bytes_ - max_bytes_ / 10; ++i)
        if (fs::remove(files[i].path, ec)) {      // (one that is being read stays)
            bytes_ -= files[i].bytes;
            ++counts_.removed;
        }
}

ShapeCache& collider_cache() {
    static ShapeCache* c = new ShapeCache();   // never destroyed: a thread may still be writing when the program ends
    return *c;
}

}  // namespace schizo::physics
