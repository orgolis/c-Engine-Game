/**
 * @file vulkan_texture_manager.cpp
 * @brief TextureManager implementation: AssetId dedup, shared defaults, cooked
 *        `.ctex` consumption, stb fallback, and in-place hot reload.
 */

#include "profiler/profiler.h"   // asset.texture as a zone (the tracking tool)
#include "vulkan_texture_manager.h"
#include "vulkan_texture.h"
#include "vulkan_device.h"
#include "vulkan_upload_batch.h"

// Asset pipeline (header-only, runtime-safe): content-addressed ids + the
// cooked-texture format/reader. The renderer target adds
// engine/core/asset_pipeline to its private include dirs for these.
#include "asset_id.h"
#include "texture_format.h"

#include <stb_image.h>   // declarations only; impl lives in vulkan_texture.cpp
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <cstdint>

namespace gws::renderer::gpu {

namespace fs = std::filesystem;

namespace {

// UTF-8 → std::filesystem::path (narrow-string fs::path goes through the ANSI
// codepage on Windows and fails for non-ASCII filenames).
fs::path u8p(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// Project-relative, separator-normalized path → stable AssetId.
uint64_t id_for(const std::string& path) {
    const std::string norm = fs::path(path).lexically_normal().generic_string();
    return schizo::assets::asset_id_from_path(norm);
}

// The cooked sibling for a source image: `<dir>/<stem>.ctex`.
std::string cooked_sibling(const std::string& path) {
    fs::path p(path);
    p.replace_extension(".ctex");
    return p.generic_string();
}

// Resolve a path independent of the launch working directory: scene/material
// data stores repo-root-relative paths, but the editor is sometimes launched
// from build-editor/bin. Try as given, then walk up a few levels.
std::string resolve_disk_path(const std::string& path) {
    std::error_code ec;
    if (path.empty() || fs::exists(u8p(path), ec)) return path;
    if (u8p(path).is_absolute()) return path;
    std::string prefix;
    for (int up = 1; up <= 4; ++up) {
        prefix += "../";
        const std::string candidate = prefix + path;
        if (fs::exists(u8p(candidate), ec)) return candidate;
    }
    return path;
}

// Cooked BC TexFormat → Vulkan format (sRGB selects the color-space variant;
// BC5 is always linear as it stores two-channel data, i.e. normals).
VkFormat bc_vkformat(schizo::assets::TexFormat f, bool srgb) {
    using TF = schizo::assets::TexFormat;
    switch (f) {
        case TF::BC1: return srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case TF::BC3: return srgb ? VK_FORMAT_BC3_SRGB_BLOCK      : VK_FORMAT_BC3_UNORM_BLOCK;
        case TF::BC5: return VK_FORMAT_BC5_UNORM_BLOCK;
        case TF::BC7: return srgb ? VK_FORMAT_BC7_SRGB_BLOCK      : VK_FORMAT_BC7_UNORM_BLOCK;
    }
    return VK_FORMAT_BC7_UNORM_BLOCK;
}

bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(u8p(path), std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize n = f.tellg();
    if (n <= 0) return false;
    f.seekg(0);
    out.resize(static_cast<size_t>(n));
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), n));
}

} // namespace

TextureManager::TextureManager(VulkanDevice* device)
    : device_(device), sampler_cache_(device) {
    default_white_  = Texture::create_default_white(device);
    default_normal_ = Texture::create_default_normal(device);
    default_black_  = Texture::create_default_black(device);
    if (!default_white_ || !default_normal_ || !default_black_) {
        spdlog::error("TextureManager: failed to create default textures");
    }
}

TextureManager::~TextureManager() = default;

bool ReadyPicture::decode(const uint8_t* bytes, size_t size) {
    int w = 0, h = 0, comp = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &comp, STBI_rgb_alpha);
    if (!pixels) return false;
    width  = static_cast<uint32_t>(w);
    height = static_cast<uint32_t>(h);
    levels = 1;
    blocks = VK_FORMAT_UNDEFINED;
    data.assign(pixels, pixels + size_t{4} * width * height);
    stbi_image_free(pixels);
    return true;
}

std::unique_ptr<Texture> ReadyPicture::make(VulkanDevice* device, UploadBatch& batch) const {
    if (data.empty()) return nullptr;
    return blocks != VK_FORMAT_UNDEFINED
        ? Texture::create_compressed(batch, device, blocks, width, height, levels, data.data(), data.size())
        : Texture::create_from_pixels(batch, device, data.data(), width, height, settings.srgb, settings.gen_mips);
}

std::shared_ptr<Texture> TextureManager::load_cooked(const std::string& ctex_path,
                                                     const SamplerDesc& sampler,
                                                     bool srgb) {
    std::vector<uint8_t> bytes;
    if (!read_file(ctex_path, bytes)) {
        spdlog::warn("TextureManager: cannot read cooked texture '{}'", ctex_path);
        return default_white_;
    }
    schizo::assets::CookedTextureView view;
    if (!view.open(bytes.data(), bytes.size())) {
        spdlog::warn("TextureManager: '{}' is not a valid cooked texture", ctex_path);
        return default_white_;
    }
    const auto  fmt      = static_cast<schizo::assets::TexFormat>(view.header->format);
    // BC blocks are stored raw; `srgb` picks the VkFormat decode variant so the
    // GPU applies sRGB->linear for colour textures (albedo/emissive). The caller
    // knows the slot's colour space (glTF loader classifies per usage).
    const VkFormat vkfmt = bc_vkformat(fmt, srgb);
    const VkSampler s    = sampler_cache_.get(sampler);
    const uint8_t* blocks     = view.blocks;
    const size_t   block_size = bytes.size() - sizeof(schizo::assets::CookedTextureHeader);

    std::shared_ptr<Texture> tex = Texture::create_compressed(
        device_, vkfmt, view.header->width, view.header->height,
        view.header->mip_count, blocks, block_size, s);
    if (!tex) {
        spdlog::warn("TextureManager: GPU rejected cooked '{}', using default", ctex_path);
        return default_white_;
    }
    return tex;
}

std::shared_ptr<Texture> TextureManager::known_(const std::string& path) const {
    const auto it = cache_.find(id_for(path));
    return it != cache_.end() ? it->second.tex.lock() : nullptr;
}

/// What is in the file, or in its cooked form. The device is not asked: only whether it takes blocks.
bool TextureManager::read_(ReadyPicture& picture) const {
    // CWD-independent + UTF-8-safe resolution of the on-disk location. The
    // cache stays keyed on the caller's original path.
    const std::string disk = resolve_disk_path(picture.file);

    // Resolve a cooked BC blob (no CPU decode): first `<cooked_root>/<stem>.ctex`
    // (assetcook output), then a `<stem>.ctex` sibling next to the source.
    std::string ctex;
    if (picture.settings.prefer_cooked) {
        std::error_code ec;
        if (!cooked_root_.empty()) {
            const std::string c =
                (fs::path(cooked_root_) / u8p(disk).stem()).generic_string() + ".ctex";
            if (fs::exists(u8p(c), ec)) ctex = c;
        }
        if (ctex.empty()) {
            const std::string c = cooked_sibling(disk);
            if (fs::exists(u8p(c), ec)) ctex = c;
        }
    }

    std::vector<uint8_t> bytes;
    if (!ctex.empty()) {
        picture.disk = ctex;
        schizo::assets::CookedTextureView view;
        if (!read_file(ctex, bytes) || !view.open(bytes.data(), bytes.size())) {
            spdlog::warn("TextureManager: '{}' is not a valid cooked texture", ctex);
            return false;
        }
        picture.width  = view.header->width;
        picture.height = view.header->height;
        picture.levels = view.header->mip_count;
        picture.blocks = bc_vkformat(static_cast<schizo::assets::TexFormat>(view.header->format), picture.settings.srgb);
        picture.data.assign(view.blocks, static_cast<const uint8_t*>(bytes.data()) + bytes.size());
        return true;
    }
    picture.disk = disk;
    std::error_code ec;
    if (!fs::exists(u8p(disk), ec)) {
        spdlog::warn("TextureManager: texture not found '{}'", picture.file);
        return false;
    }
    if (read_file(disk, bytes) && picture.decode(bytes.data(), bytes.size())) return true;
    spdlog::error("TextureManager: '{}' cannot be read: {}", disk, bytes.empty() ? "empty or locked" : stbi_failure_reason());
    return false;
}

bool TextureManager::read(ReadyPicture& picture) const {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        picture.shared = known_(picture.file);
    }
    return picture.shared || read_(picture);
}

std::shared_ptr<Texture> TextureManager::adopt_(const ReadyPicture& picture, std::shared_ptr<Texture> texture) {
    const uint64_t id = id_for(picture.file);
    Entry& entry = cache_[id];
    if (auto known = entry.tex.lock()) return known;
    if (entry.watch_token) watcher_.unwatch(entry.watch_token);      // it was here before, and has gone
    if (!texture) { cache_.erase(id); return nullptr; }
    texture->use_sampler(sampler_cache_.get(picture.settings.sampler));
    entry = Entry{};
    entry.path           = picture.disk;
    entry.settings       = picture.settings;
    entry.hot_reloadable = picture.blocks == VK_FORMAT_UNDEFINED;   // BC blob: can't reload_from_pixels
    // Register with the shared watcher. The callback only FLAGS the asset —
    // decoding and the GPU upload happen in poll_hot_reload on the caller's
    // thread, outside this mutex, because reload needs device_->wait_idle().
    if (entry.hot_reloadable)
        entry.watch_token = watcher_.watch(entry.path, [this, id](const std::string&) { dirty_.push_back(id); });
    entry.tex = texture;
    return texture;
}

std::shared_ptr<Texture> TextureManager::adopt(const ReadyPicture& picture, std::shared_ptr<Texture> texture) {
    std::lock_guard<std::mutex> lk(mutex_);
    return adopt_(picture, std::move(texture));
}

std::shared_ptr<Texture> TextureManager::load(const std::string& path,
                                              const TextureImportSettings& settings) {
    GWS_PROFILE_ZONE("asset.texture");
    std::lock_guard<std::mutex> lk(mutex_);
    if (auto sp = known_(path)) return sp;   // cache hit, still alive

    ReadyPicture picture;
    picture.file     = path;
    picture.settings = settings;
    if (!read_(picture)) return default_white_;
    UploadBatch batch(device_);
    std::shared_ptr<Texture> tex = picture.make(device_, batch);
    if (!tex || !batch.flush()) {
        batch.drop();
        spdlog::warn("TextureManager: the graphics card did not take '{}', using default white", picture.disk);
        return default_white_;
    }
    return adopt_(picture, std::move(tex));
}

void TextureManager::poll_hot_reload() {
    // The watcher decides WHICH files changed (and, importantly, that they have
    // finished being written). It is not thread-safe and load() registers new
    // watches from whatever thread requested a texture, so its list is guarded
    // by the same mutex as the cache. The callbacks only append to dirty_ and
    // never re-enter the manager, so this cannot deadlock.
    std::vector<uint64_t> dirty;
    {
        using namespace std::chrono;
        const double now_s =
            duration<double>(steady_clock::now().time_since_epoch()).count();
        std::lock_guard<std::mutex> lk(mutex_);
        watcher_.poll_behind(now_s);
        if (dirty_.empty()) return;
        dirty.swap(dirty_);
    }
    std::sort(dirty.begin(), dirty.end());
    dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());

    std::vector<std::pair<uint64_t, Texture*>> reloaded;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const uint64_t id : dirty) {
            auto it = cache_.find(id);
            if (it == cache_.end()) continue;
            Entry& e = it->second;
            if (!e.hot_reloadable) continue;
            auto sp = e.tex.lock();
            if (!sp) continue;

            // Decode from bytes (UTF-8-safe; stbi_load's narrow fopen fails
            // for non-ASCII filenames on Windows).
            std::vector<uint8_t> bytes;
            if (!read_file(e.path, bytes)) {
                spdlog::warn("TextureManager: hot-reload read failed '{}'", e.path);
                continue;
            }
            int w = 0, h = 0, comp = 0;
            stbi_uc* pixels = stbi_load_from_memory(bytes.data(),
                                                    static_cast<int>(bytes.size()),
                                                    &w, &h, &comp, STBI_rgb_alpha);
            if (!pixels) {
                spdlog::warn("TextureManager: hot-reload decode failed '{}'", e.path);
                continue;
            }
            device_->wait_idle();  // no in-flight use of the old image
            const bool ok = sp->reload_from_pixels(pixels, static_cast<uint32_t>(w),
                                                   static_cast<uint32_t>(h),
                                                   e.settings.srgb, e.settings.gen_mips);
            stbi_image_free(pixels);
            if (ok) {
                spdlog::info("TextureManager: hot-reloaded '{}' (gen {})", e.path, sp->generation());
                reloaded.emplace_back(id, sp.get());
            }
        }
    }
    // Notify outside the lock (listeners may re-enter the manager).
    for (auto& [id, tex] : reloaded)
        for (auto& cb : listeners_) cb(id, tex);
}

size_t TextureManager::live_texture_count() const {
    std::lock_guard<std::mutex> lk(mutex_);
    size_t n = 0;
    for (auto& [id, e] : cache_) (void)id, n += (e.tex.use_count() > 0 ? 1 : 0);
    return n;
}

} // namespace gws::renderer::gpu
