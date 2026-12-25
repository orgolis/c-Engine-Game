#include "audio/sound_file.h"

#include <miniaudio.h>      // declarations only — impl lives in the miniaudio lib

#include <cstdint>
#include <cstdio>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/stat.h>
#include <filesystem>
#endif

namespace gws::audio {

namespace {

#ifdef _WIN32

// As UTF-8 first: the other functions of Windows take the path in the code page of the
// machine and do not find a Cyrillic name.
constexpr UINT kPages[] = {CP_UTF8, CP_ACP};

std::wstring wide_of(const std::string& path, UINT page) {
    const int n = MultiByteToWideChar(page, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring wide(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(page, 0, path.c_str(), -1, wide.data(), n);
    wide.pop_back();      // the zero at the end
    return wide;
}

// Others may write, rename and delete the file while it is open here. fopen does not
// allow the last two. (Putting another file in its place works only while it is closed:
// SampleReader::let_go.)
HANDLE open_handle(const std::string& path, DWORD access) {
    for (const UINT page : kPages) {
        const std::wstring wide = wide_of(path, page);
        if (wide.empty()) continue;
        const HANDLE h = CreateFileW(wide.c_str(), access,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return INVALID_HANDLE_VALUE;
}

FileStamp stamp_of_handle(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION i{};
    if (!GetFileInformationByHandle(h, &i)) return {};
    return {(static_cast<uint64_t>(i.nFileSizeHigh) << 32) | i.nFileSizeLow,
            (static_cast<uint64_t>(i.ftLastWriteTime.dwHighDateTime) << 32) | i.ftLastWriteTime.dwLowDateTime};
}

FileStamp stamp_of_file(std::FILE* f) { return stamp_of_handle(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)))); }

std::FILE* open_file(const std::string& path) {
    const HANDLE h = open_handle(path, GENERIC_READ);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
    if (fd < 0) { CloseHandle(h); return nullptr; }
    std::FILE* f = _fdopen(fd, "rb");
    if (!f) _close(fd);
    return f;
}

#else

FileStamp stamp_from(const struct stat& s) {
#ifdef __APPLE__
    const auto& t = s.st_mtimespec;
#else
    const auto& t = s.st_mtim;
#endif
    return {static_cast<uint64_t>(s.st_size),
            static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec)};
}

FileStamp stamp_of_file(std::FILE* f) {
    struct stat s {};
    return fstat(fileno(f), &s) == 0 ? stamp_from(s) : FileStamp{};
}

std::FILE* open_file(const std::string& path) { return std::fopen(path.c_str(), "rb"); }

#endif

int64_t place_in(std::FILE* f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return static_cast<int64_t>(ftello(f));
#endif
}
bool go_to(std::FILE* f, int64_t at, int from) {
#ifdef _WIN32
    return _fseeki64(f, at, from) == 0;
#else
    return fseeko(f, static_cast<off_t>(at), from) == 0;
#endif
}

size_t on_read(ma_decoder* d, void* out, size_t bytes) {
    std::FILE* f = *static_cast<std::FILE**>(d->pUserData);
    return f ? std::fread(out, 1, bytes, f) : 0;
}

ma_bool32 on_seek(ma_decoder* d, int offset, ma_seek_origin origin) {
    std::FILE* f = *static_cast<std::FILE**>(d->pUserData);
    return f && go_to(f, offset, origin == ma_seek_origin_start ? SEEK_SET : SEEK_CUR);
}

// The decoder keeps pointers into itself: it is made in its place and never moved.
class FileReader final : public SampleReader {
public:
    ~FileReader() override {
        if (ready_) ma_decoder_uninit(&decoder_);
        if (file_) std::fclose(file_);
    }
    bool open(const std::string& path, uint32_t channels, uint32_t rate) {
        path_ = path;
        file_ = open_file(path);
        if (!file_) return false;
        stamp_ = stamp_of_file(file_);
        const ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, channels, rate);
        ready_ = ma_decoder_init(on_read, on_seek, &file_, &cfg, &decoder_) == MA_SUCCESS;
        return ready_ && decoder_.outputChannels && decoder_.outputSampleRate;
    }
    uint32_t channels() const override { return decoder_.outputChannels; }
    uint32_t sample_rate() const override { return decoder_.outputSampleRate; }
    uint64_t length() override { return ma_decoder_get_length_in_pcm_frames(&decoder_); }
    uint64_t read(float* out, uint64_t frames) override { return ma_decoder_read_pcm_frames(&decoder_, out, frames); }
    bool     seek(uint64_t frame) override { return ma_decoder_seek_to_pcm_frame(&decoder_, frame) == MA_SUCCESS; }

    void let_go() override {
        if (!file_) return;
        place_ = place_in(file_);
        std::fclose(file_);
        file_ = nullptr;
    }
    bool hold() override {
        if (file_) return true;
        file_ = open_file(path_);
        return file_ && go_to(file_, place_, SEEK_SET);
    }
    bool changed() const override { return !file_ || stamp_of_file(file_) != stamp_; }

    const FileStamp& stamp() const { return stamp_; }

private:
    ma_decoder decoder_{};
    std::FILE* file_  = nullptr;    // null while it is let go
    int64_t    place_ = 0;          // where it was then
    std::string path_;
    FileStamp  stamp_{};
    bool       ready_ = false;
};

}  // namespace

FileStamp stamp_of(const std::string& path) {
#ifdef _WIN32
    const HANDLE h = open_handle(path, FILE_READ_ATTRIBUTES);
    if (h == INVALID_HANDLE_VALUE) return {};
    const FileStamp s = stamp_of_handle(h);
    CloseHandle(h);
    return s;
#else
    struct stat s {};
    return ::stat(path.c_str(), &s) == 0 ? stamp_from(s) : FileStamp{};
#endif
}

std::string whole_path(const std::string& path) {
#ifdef _WIN32
    for (const UINT page : kPages) {
        const std::wstring wide = wide_of(path, page);
        if (wide.empty() || GetFileAttributesW(wide.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        std::wstring full(GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr), L'\0');
        full.resize(GetFullPathNameW(wide.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr));
        const int size = static_cast<int>(full.size());
        std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, full.data(), size, nullptr, 0, nullptr, nullptr)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, full.data(), size, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
        if (!out.empty()) return out;
    }
    return path;
#else
    std::error_code ec;
    const auto full = std::filesystem::absolute(path, ec);
    return ec ? path : full.string();
#endif
}

std::unique_ptr<SampleReader> open_sound_file(const std::string& path, uint32_t channels,
                                              uint32_t sample_rate, FileStamp* stamp) {
    auto r = std::make_unique<FileReader>();
    if (!r->open(path, channels, sample_rate)) return nullptr;
    if (stamp) *stamp = r->stamp();
    return r;
}

}  // namespace gws::audio
