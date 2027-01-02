#include "kept_files.h"
#include "shared_store.h"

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

namespace gws::assets {
namespace fs = std::filesystem;
namespace {

struct Header {
    char     magic[8] = {};
    uint64_t version = 0;
    uint64_t key[2] = {};
    uint64_t size = 0;       // of what follows
    uint64_t sum[2] = {};    // over it
};
static_assert(sizeof(Header) == 56);

Header header_for(const char (&magic)[8], const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents) {
    ContentHash sum;
    sum.add(contents.data(), contents.size());
    Header h;
    std::memcpy(h.magic, magic, sizeof h.magic);
    h.version = version;
    h.key[0] = key.a;
    h.key[1] = key.b;
    h.size = contents.size();
    h.sum[0] = sum.a;
    h.sum[1] = sum.b;
    return h;
}

// Two editors may write the same one at the same moment.
std::string own_ending(const std::string& half) {
    static const uint64_t process = (static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^
                                    static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    static std::atomic<uint32_t> count{0};
    return "." + std::to_string(process) + "_" + std::to_string(++count) + half;
}

}  // namespace

void ContentHash::add(const void* bytes, size_t n) {
    auto mix = [this](uint64_t w) {
        a = (a ^ w) * 0x9FB21C651E98DF25ull;
        a ^= a >> 32;
        b = (((b << 27) | (b >> 37)) + w) * 0xD6E8FEB86659FD93ull;
    };
    const unsigned char* p = static_cast<const unsigned char*>(bytes);
    mix(static_cast<uint64_t>(n));
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t w;
        std::memcpy(&w, p, 8);
        mix(w);
    }
    if (n) {
        uint64_t w = 0;
        std::memcpy(&w, p, n);
        mix(w);
    }
}

KeptFiles::KeptFiles(const char (&magic)[9], std::string ending, std::string what)
    : kept_(std::move(ending)), half_(kept_ + "_tmp"), what_(std::move(what)) {
    std::memcpy(magic_, magic, sizeof magic_);
}

void KeptFiles::use(fs::path folder, uint64_t max_bytes) {
    std::lock_guard<std::mutex> lk(m_);
    folder_ = std::move(folder);
    max_bytes_ = max_bytes;
    counted_ = false;
}

void KeptFiles::share(SharedStore* with) {
    std::lock_guard<std::mutex> lk(m_);
    shared_ = with;
}

bool KeptFiles::on() const {
    std::lock_guard<std::mutex> lk(m_);
    return !folder_.empty() || (shared_ && shared_->on());
}

KeptFiles::Counts KeptFiles::counts() const {
    std::lock_guard<std::mutex> lk(m_);
    return counts_;
}

std::string KeptFiles::name_of(ContentHash key, uint64_t version) const {
    key.value(version);
    char name[40];
    std::snprintf(name, sizeof name, "%016llx%016llx", static_cast<unsigned long long>(key.a), static_cast<unsigned long long>(key.b));
    return std::string(name) + kept_;
}

std::vector<unsigned char> KeptFiles::load(const ContentHash& key, uint64_t version) {
    fs::path folder;
    SharedStore* shared;
    { std::lock_guard<std::mutex> lk(m_); folder = folder_; shared = shared_; }
    const std::string name = name_of(key, version);
    std::vector<unsigned char> contents;
    if (!folder.empty()) {
        const fs::path file = folder / name;
        bool there = false, good = false;
        {
            std::ifstream f(file, std::ios::binary | std::ios::ate);
            there = static_cast<bool>(f);
            const std::streamoff size = there ? static_cast<std::streamoff>(f.tellg()) : 0;
            Header h;
            if (there) f.seekg(0);
            // The room for the contents is asked for by what is there, not by what the file says.
            if (size > static_cast<std::streamoff>(sizeof h) && f.read(reinterpret_cast<char*>(&h), sizeof h) &&
                h.size == static_cast<uint64_t>(size) - sizeof h) {
                contents.resize(static_cast<size_t>(h.size));
                if (f.read(reinterpret_cast<char*>(contents.data()), static_cast<std::streamsize>(contents.size()))) {
                    const Header want = header_for(magic_, key, version, contents);
                    good = std::memcmp(&h, &want, sizeof h) == 0;
                }
            }
        }
        std::error_code ec;
        if (good) fs::last_write_time(file, fs::file_time_type::clock::now(), ec);   // used: it is not the next to go
        else if (there) spdlog::warn("[cache] a kept {} is damaged or not one of ours; it is made again", what_);
        if (there) {
            std::lock_guard<std::mutex> lk(m_);
            ++(good ? counts_.found : counts_.refused);
        }
        if (good) return contents;
        contents.clear();
    }
    std::vector<unsigned char> whole;
    if (!shared || !shared->get(name, whole)) return {};
    Header h;
    if (whole.size() > sizeof h) {
        std::memcpy(&h, whole.data(), sizeof h);
        contents.assign(whole.begin() + sizeof h, whole.end());
        const Header want = header_for(magic_, key, version, contents);
        if (std::memcmp(&h, &want, sizeof h) == 0) {
            if (!folder.empty()) write(folder, name, whole);
            std::lock_guard<std::mutex> lk(m_);
            ++counts_.from_others;
            return contents;
        }
    }
    spdlog::warn("[cache] a {} in the shared cache is damaged; it is made here", what_);
    std::lock_guard<std::mutex> lk(m_);
    ++counts_.refused;
    return {};
}

void KeptFiles::save(const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents) {
    fs::path folder;
    SharedStore* shared;
    {
        std::lock_guard<std::mutex> lk(m_);
        folder = folder_;
        shared = shared_ && shared_->on() ? shared_ : nullptr;
    }
    if (contents.empty() || (folder.empty() && !shared)) return;
    const Header h = header_for(magic_, key, version, contents);
    std::vector<unsigned char> whole(sizeof h + contents.size());
    std::memcpy(whole.data(), &h, sizeof h);
    std::memcpy(whole.data() + sizeof h, contents.data(), contents.size());
    const std::string name = name_of(key, version);
    if (!folder.empty()) write(folder, name, whole);
    if (shared) shared->put(name, std::move(whole));
}

void KeptFiles::write(const fs::path& folder, const std::string& name, const std::vector<unsigned char>& whole) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (whole.size() > max_bytes_) return;
    }
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / name;
    fs::path half = file;
    half += own_ending(half_);
    bool written = false;
    {
        std::ofstream f(half, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(whole.data()), static_cast<std::streamsize>(whole.size()));
        f.close();
        written = !f.fail();
    }
    if (written) {
        fs::rename(half, file, ec);
        written = !ec;
    }
    if (!written) {      // a full disk, a folder one may not write to: the thing itself is there all the same
        fs::remove(half, ec);
        std::lock_guard<std::mutex> lk(m_);
        if (!std::exchange(said_, true)) spdlog::warn("[cache] a {} could not be kept on disk; it will be made again at the next start", what_);
        return;
    }
    std::lock_guard<std::mutex> lk(m_);
    ++counts_.written;
    bytes_ += whole.size();
    if (folder == folder_ && (!counted_ || bytes_ > max_bytes_)) make_room();
}

void KeptFiles::make_room() {
    struct File { fs::path path; fs::file_time_type used; uint64_t bytes; };
    std::vector<File> files;
    std::error_code ec;
    bytes_ = 0;
    const auto now = fs::file_time_type::clock::now();
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        const fs::path& p = it->path();
        const bool kept = p.extension() == kept_, half = p.extension() == half_;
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

}  // namespace gws::assets
