#include "material_pictures.h"

#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <utility>

#include <spdlog/spdlog.h>

#include "jobs/task_runner.h"
#include "profiler/live_switches.h"
#include "profiler/profiler.h"

namespace schizo::editor {

using namespace gws::renderer::gpu;

namespace {
constexpr size_t   kAtOnce   = 4;               // the workers also have models to read
constexpr uint64_t kPutBytes = 32ull << 20;     // that are copied within one frame (one picture is always)
constexpr uint64_t kKeep     = 4;               // frames that what is not needed any more lives (two are on their way at a time)
}  // namespace

struct MaterialPictures::Job {
    explicit Job(VulkanDevice* device) : batch(device) {}
    ~Job() { batch.drop(); }                    // (given up: nothing to upload any more)
    std::shared_ptr<Coming>  of;
    ReadyPicture             picture;
    std::unique_ptr<Texture> made;
    UploadBatch              batch;             // (declared last: what it still holds goes before the texture)
    bool                     ok = false;
    std::atomic<bool>        done{false};
};

bool MaterialPictures::on() const {
    return tasks_ && !::gws::live::on(::gws::live::ModelsAtOnce) && !::gws::live::on(::gws::live::LoadAtOnce);
}

std::shared_ptr<MaterialPictures::Coming> MaterialPictures::want(const std::string& path, bool srgb) {
    std::weak_ptr<Coming>& known = known_[path];
    if (auto c = known.lock(); c && !c->here) return c;
    auto c = std::make_shared<Coming>();
    c->path = path;
    c->srgb = srgb;
    known   = c;
    next_.push_back(c);
    return c;
}

void MaterialPictures::keep(std::unique_ptr<Material> old) {
    if (!old) return;
    Gone g;
    g.material = std::move(old);
    g.frame    = frame_;
    gone_.push_back(std::move(g));
}

void MaterialPictures::frame(VkCommandBuffer cmd, VulkanDevice* device, TextureManager* textures) {
    GWS_PROFILE_ZONE("materials.pictures");
    ++frame_;
    while (!gone_.empty() && gone_.front().frame + kKeep <= frame_) gone_.pop_front();
    if (!loading()) return;

    uint64_t bytes = 0;
    for (size_t i = 0; i < reading_.size();) {
        Job& job = *reading_[i];
        if (!job.done.load(std::memory_order_acquire)) { ++i; continue; }
        const uint64_t size = job.batch.bytes();
        if (bytes > 0 && bytes + size > kPutBytes) break;
        bytes += size;
        Coming& c = *job.of;
        if (!job.ok) {
            job.batch.drop();
            spdlog::warn("[MaterialCache] texture '{}' failed to load — slot falls back to the engine default", c.path);
        } else if (job.picture.shared) {
            c.texture = job.picture.shared;
        } else {
            Gone g;
            g.staging = job.batch.record(cmd);
            g.texture = std::move(job.made);
            c.texture = textures->adopt(job.picture, g.texture);      // another one when somebody else has brought it meanwhile
            g.other   = c.texture;                                    // also when the material has gone already
            g.frame   = frame_;
            gone_.push_back(std::move(g));
        }
        c.here = true;
        known_.erase(c.path);
        reading_.erase(reading_.begin() + static_cast<std::ptrdiff_t>(i));
    }

    while (!next_.empty() && reading_.size() < kAtOnce && tasks_) {
        const std::shared_ptr<Coming> c = next_.front().lock();
        next_.pop_front();
        if (!c) continue;      // nobody wants it any more
        auto job = std::make_shared<Job>(device);
        job->of  = c;
        job->picture.file              = c->path;
        job->picture.settings.srgb     = c->srgb;
        job->picture.settings.gen_mips = true;
        reading_.push_back(job);
        tasks_->submit("Picture " + c->path.substr(c->path.find_last_of("/\\") + 1), [job, device, textures](gws::tasks::TaskContext&) {
            try {
                job->ok = textures->read(job->picture);
                if (job->ok && !job->picture.shared) {
                    job->made = job->picture.make(device, job->batch);
                    job->ok   = job->made != nullptr;
                    job->picture.data = {};      // in staging memory now
                }
            } catch (const std::exception& e) {
                job->ok = false;
                spdlog::error("[MaterialCache] '{}': {}", job->picture.file, e.what());
            }
            job->done.store(true, std::memory_order_release);
        }, [job](const gws::tasks::TaskInfo&) {
            job->done.store(true, std::memory_order_release);      // cancelled before it began: not ok
        });
    }
}

void MaterialPictures::clear() {
    reading_.clear();
    next_.clear();
    known_.clear();
    gone_.clear();
}

}  // namespace schizo::editor
