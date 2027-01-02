// ============================================================================
// The models of a scene, near first and as many as the graphics card has room for
// (AssetMeshCache::frame). Which ones: engine/core/world/near_first.h.
//
//   Fresh     somebody asked for it. Its file has not been looked at
//   Looking   a worker reads what the file says of itself: how large, how many points
//   Known     that much is known. It waits until it is wanted and its turn
//   Reading   a worker reads it and makes it ready for the card (read_model.h)
//   Ready     it is in main memory and waits for room
//   Putting   a worker makes its buffers and fills staging memory
//   There     the commands that copy it are in this frame, or were in one before
//   Failed    it cannot be read
//
// Nothing here waits for the card. What is taken away lives until no frame can need it.
// ============================================================================
#include "scene_render_bridge.h"

#include "cooked_mesh_loader.h"
#include "jobs/task_runner.h"
#include "profiler/live_switches.h"
#include "profiler/profiler.h"
#include "vk_mem_alloc.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_ready_model.h"
#include "vulkan/vulkan_upload_batch.h"
#include "world/near_first.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace schizo::editor {

using namespace gws::renderer::gpu;
using schizo::world::NearFirst;

namespace {
constexpr size_t   kLooks     = 2;                  // tasks that look at files, at a time ...
constexpr size_t   kLookAt    = 64;                 // ... and how many files each
constexpr size_t   kReads     = 12;                 // models that are read or ready, at a time
constexpr uint64_t kPutBytes  = 32ull << 20;        // that are copied within one frame (one model is always)
constexpr double   kPutTime   = 0.002;              // seconds of the frame for their materials
constexpr double   kFreeTime  = 0.001;              // and to free what nobody needs
constexpr uint64_t kKeep      = 4;                  // frames that what is taken away lives (two are on their way at a time)
constexpr uint64_t kAsked     = 60;                 // frames that one counts as used after it was asked for
constexpr double   kOften     = 0.1, kSeldom = 0.5; // seconds between two looks at who uses what ...
constexpr float    kJump      = 50.0f;              // ... and metres after which it is time at once
constexpr uint64_t kRayBytes  = 64;                 // that ray tracing keeps for each triangle, about

uint64_t g_frames = 0;
/// In a run that has to come out the same each time it is the frames that count, not the clock.
double now() {
    if (gws::tasks::TaskRunner::waits_for_all()) return 1.0 + static_cast<double>(g_frames) / 60.0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
double mb(uint64_t bytes) { return static_cast<double>(bytes) / 1048576.0; }

/// One on its way to the card. A worker and the frame both hold it.
struct Put {
    enum : int { Waiting, Working, Done, Off };
    std::atomic<int>                  state{Waiting};
    std::shared_ptr<ReadyModel>       model;
    std::unique_ptr<UploadBatch>      batch;
    std::unique_ptr<Scene>            scene = std::make_unique<Scene>();
    bool                              ok = false;

    /// Nobody wants it. After this no worker touches it.
    void give_up() {
        int waiting = Waiting;
        if (!state.compare_exchange_strong(waiting, Off))
            while (state.load(std::memory_order_acquire) == Working) std::this_thread::yield();
        if (batch) batch->drop();      // (no commands had it: the card has never seen what follows)
        scene.reset();
    }
};

/// What a look at a file found.
struct Look {
    uint32_t                        nr = 0, turn = 0;
    std::string                     path, disk;
    gws::assets::AssetWatcher::State file;
    GltfLoader::Header              header;
    bool                            says = false;      // the header is right
};

uint64_t bytes_of(const Scene& scene) {
    uint64_t all = 0;
    for (const auto& m : scene.meshes)
        if (m) all += uint64_t{m->vertex_count()} * sizeof(CardVertex) + 8 * (m->has_colors() ? uint64_t{m->vertex_count()} : 1) +   // (one white for all)
                      uint64_t{m->index_count()} * m->index_size();
    for (const auto& t : scene.textures)
        if (t) all += uint64_t{t->width()} * t->height() * 4 / 3 * 4;
    return all;
}
uint64_t triangles_of(const Scene& scene) {
    uint64_t all = 0;
    for (const auto& m : scene.meshes)
        if (m) for (const Submesh& part : m->submeshes()) all += part.index_count() / 3;
    return all;
}
}  // namespace

struct AssetMeshCache::Stream {
    enum class Step : uint8_t { Fresh, Looking, Known, Reading, Ready, Putting, There, Failed };
    struct One {
        Model*      model = nullptr;
        std::string path, disk;
        Step        step = Step::Fresh;
        uint32_t    turn = 0;               // another one when its file changed: what is on its way is of the old one
        uint64_t    bytes = 0;              // on the card; before it was read once, about
        uint64_t    triangles = 0;
        double      used = 0.0;             // when somebody last did
        uint64_t    asked = 0;              // the frame in which it was asked for directly
        std::shared_ptr<ReadyModel> ready;
        std::shared_ptr<Put>        put;
    };
    /// Taken away, and not yet freed.
    struct Gone {
        std::unique_ptr<Scene>                scene;
        std::vector<std::shared_ptr<Texture>> pictures;
        UploadBatch::Memory                   staging;
        uint64_t bytes = 0, frame = 0;
    };

    std::vector<One>       all;
    std::vector<NearFirst> where;           // of each of them, as of the last look at who uses them
    world::NearFirstPlan   plan;
    std::deque<Gone>       gone;
    std::vector<uint32_t>  ready, putting;  // in that step, and of `all`
    size_t   fresh = 0, looking = 0, reading = 0;
    uint32_t life = 0;                      // counts how often everything was forgotten: what comes later is not wanted
    uint64_t frame = 1;

    View     view{};
    uint64_t live = 0;                      // bytes that are there or being put
    uint64_t dying = 0;                     // and that are taken away and not freed
    uint64_t budget = UINT64_MAX;
    uint64_t ceiling = UINT64_MAX;          // the card had no more, whatever the driver says
    double   ceiling_until = 0.0;
    world::SteadyRoom room;
    double   looked_at_room = -1.0;
    uint64_t told = 0;                      // the budget somebody had set then: another one counts at once

    bool     again = true;                  // somebody new: who uses what is not known
    double   next_users = 0.0, last_users = 0.0;
    glm::vec3 seen_from{0.0f};              // where the camera was then
    bool     replan = true, planned = false;
    bool     unsure = true;                 // what is wanted may be something else than the plan says
    double   last_frame = 0.0;
    size_t   next_fetch = 0;                // of plan.fetch

    const void* scene = nullptr;
    double   opened = 0.0;
    bool     missed = false, near_said = false, all_said = false;
    bool     too_large_said = false;

    uint64_t weight(const One& o) const { return o.bytes + (view.rays ? o.triangles * kRayBytes : 0); }
    bool     card_has(const One& o) const { return o.step == Step::There || o.step == Step::Putting; }
    float    turn_of(uint32_t nr) const { return where[nr].distance >= NearFirst::kSpare ? where[nr].distance : where[nr].turn(); }
    bool     wanted(uint32_t nr) const { return std::find(plan.fetch.begin(), plan.fetch.end(), nr) != plan.fetch.end(); }

    void forget_put(One& o) {
        o.put->give_up();
        o.put.reset();
        live -= std::min(live, weight(o));
    }
    void free_gone(uint64_t keep, double seconds) {
        const double until = now() + seconds;
        while (!gone.empty() && gone.front().frame + keep <= frame) {
            dying -= gone.front().bytes;
            gone.pop_front();
            if (now() > until) break;
        }
    }
};

/// Asked for, for the first time or since its file changed.
void AssetMeshCache::enter(const std::string& path, Model& m) {
    Stream& s = *stream_;
    if (m.nr == Model::kNone) {
        m.nr = static_cast<uint32_t>(s.all.size());
        s.all.emplace_back();
        s.all.back().model = &m;
        s.all.back().path  = path;
        s.where.emplace_back();
    }
    m.state = Model::State::Streamed;
    Stream::One& o = s.all[m.nr];
    o.step = Stream::Step::Fresh;
    o.used = now();
    ++s.fresh;
    s.again = s.missed = true;
}

void AssetMeshCache::asked_for(const Model& m) {
    if (m.nr == Model::kNone) return;
    Stream& s = *stream_;
    if (s.all[m.nr].asked + kAsked < s.frame) s.again = true;
    s.all[m.nr].asked = s.frame;
}

/// One that was read before there was a stream, or cannot be.
void AssetMeshCache::adopt(const std::string& path, Model& m) {
    if (m.nr != Model::kNone || m.state != Model::State::Done) return;
    Stream& s = *stream_;
    m.nr = static_cast<uint32_t>(s.all.size());
    Stream::One o;
    o.model = &m;
    o.path  = path;
    o.disk  = resolve_asset_path(path);
    o.step  = m.scene ? Stream::Step::There : Stream::Step::Failed;
    o.used  = now();
    if (m.scene) {
        m.state     = Model::State::Streamed;
        o.bytes     = bytes_of(*m.scene);
        o.triangles = triangles_of(*m.scene);
        s.live += s.weight(o);
    }
    s.all.push_back(std::move(o));
    s.where.emplace_back();
    s.again = true;
}

/// Its file is another one now. False: the stream does not have it.
bool AssetMeshCache::changed_on_disk(Model& m) {
    if (m.nr == Model::kNone) return false;
    Stream& s = *stream_;
    Stream::One& o = s.all[m.nr];
    using Step = Stream::Step;
    if (o.step == Step::Fresh) return true;
    if (o.step == Step::Looking) o.step = Step::Failed;
    ++o.turn;                       // what a worker reads now is of the old one
    if (o.step == Step::There) {
        s.live  -= std::min(s.live, s.weight(o));
        s.dying += s.weight(o);
        s.gone.push_back({std::move(m.scene), {}, {}, s.weight(o), s.frame});
    }
    if (o.step == Step::Ready) std::erase(s.ready, m.nr);
    if (o.step == Step::Putting) { s.forget_put(o); std::erase(s.putting, m.nr); }
    o.ready.reset();
    const uint32_t nr = m.nr;
    m       = Model{};              // wanted(): whoever shows it asks for it
    m.nr    = nr;
    m.stamp = ++changes_;
    o.step   = Step::Failed;        // (stands aside until then)
    s.where[nr].there = false;
    s.replan = true;
    return true;
}

void AssetMeshCache::leave_stream() {
    Stream& s = *stream_;
    for (Stream::One& o : s.all) {
        if (o.put) s.forget_put(o);
        Model& m = *o.model;
        m.nr = Model::kNone;
        if (m.state != Model::State::Streamed) continue;
        m.state = m.scene ? Model::State::Done : Model::State::Wanted;
        if (!m.scene) m.stamp = ++changes_;
    }
    s.all.clear();
    s.where.clear();
    s.ready.clear();
    s.putting.clear();
    s.plan  = {};
    s.live  = 0;
    s.fresh = s.looking = s.reading = 0;
    ++s.life;
    streams_ = false;
}

void AssetMeshCache::drop_stream() {
    if (!stream_) return;
    if (streams_) leave_stream();
    stream_.reset();
}

bool AssetMeshCache::ask_for_users(const void* scene) const {
    return streams_ && (stream_->again || scene != stream_->scene || now() >= stream_->next_users);
}

void AssetMeshCache::users(const std::vector<User>& all, const void* scene) {
    GWS_PROFILE_ZONE("models.users");
    if (!streams_) return;
    Stream& s = *stream_;
    const double t = now();
    if (scene != s.scene) {
        s.scene  = scene;
        s.opened = t;
        s.again     = true;             // (what the plan says is of the one before)
        s.missed    = std::any_of(all.begin(), all.end(), [](const User& u) { return u.model != nullptr; });     // said even when all of it is there already
        s.near_said = s.all_said = false;
    }
    for (NearFirst& w : s.where) {
        w.distance = NearFirst::kNobody;
        w.size     = 0.0f;
        w.ahead    = false;
    }
    const View& v = s.view;
    for (const User& u : all) {
        if (!u.model || u.model->nr == Model::kNone) continue;
        NearFirst& w = s.where[u.model->nr];
        if (u.asleep) { w.distance = std::min(w.distance, NearFirst::kSpare); continue; }
        float distance = world::distance_to_box(v.eye, u.box.min, u.box.max);
        for (const glm::vec3& p : v.others) distance = std::min(distance, world::distance_to_box(p, u.box.min, u.box.max));
        const float half = u.box.bounding_radius();
        w.distance = std::min(w.distance, distance);
        w.size     = std::max(w.size, half);
        w.ahead    = w.ahead || glm::dot(u.box.center() - v.eye, v.ahead) > -half;
    }
    bool settled = true;
    for (size_t i = 0; i < s.all.size(); ++i) {
        Stream::One& o = s.all[i];
        if (o.asked && o.asked + kAsked >= s.frame) { s.where[i].distance = 0.0f; s.where[i].ahead = true; }
        if (s.where[i].distance < NearFirst::kNobody) o.used = t;
        settled = settled && (o.step == Stream::Step::There || o.step == Stream::Step::Failed);
    }
    s.seen_from  = v.eye;
    s.last_users = t;
    s.next_users = t + (settled ? kSeldom : kOften);
    s.unsure     = s.unsure || s.again;
    s.again      = false;
    s.replan     = true;
}

void AssetMeshCache::frame(VkCommandBuffer cmd, const View& view) {
    GWS_PROFILE_ZONE("models.stream");
    const bool on = tasks_ && !::gws::live::on(::gws::live::ModelsAtOnce);
    if (!on && !stream_) return;
    if (!stream_) stream_ = std::make_shared<Stream>();
    Stream& s = *stream_;
    using Step = Stream::Step;
    ++s.frame;
    ++g_frames;
    s.free_gone(kKeep, kFreeTime);
    if (!on) {
        if (streams_) leave_stream();
        return;
    }
    const double t = now();
    const bool rays = s.view.rays;
    s.view = view;
    if (!streams_) {
        streams_ = true;
        for (auto& [path, m] : models_) adopt(path, m);
    } else if (rays != view.rays) {      // each weighs something else now
        s.live = 0;
        for (const Stream::One& o : s.all) if (s.card_has(o)) s.live += s.weight(o);
    }
    // A while without a picture (the window was minimized): it does not count, or all would be unused.
    if (const double gap = t - s.last_frame; s.last_frame > 0.0 && gap > 0.5) {
        for (Stream::One& o : s.all) o.used += gap;
        s.last_users += gap;
        s.next_users  = t;
    }
    s.last_frame = t;
    if (glm::distance(view.eye, s.seen_from) > kJump) s.again = true;
    if (s.last_users == 0.0) s.last_users = t;
    if (t - s.last_users > 2.0 * kSeldom) users({}, s.scene);      // no list was made: only who asks directly counts

    // ---- how much room there is
    if (t - s.looked_at_room >= kOften || view.budget != s.told) {
        s.looked_at_room = t;
        s.told           = view.budget;
        uint64_t room = view.budget;
        if (room == 0) {
            const VkPhysicalDeviceMemoryProperties* heaps = nullptr;
            VmaBudget of[VK_MAX_MEMORY_HEAPS]{};
            vmaGetMemoryProperties(view.device->allocator(), &heaps);
            vmaGetHeapBudgets(view.device->allocator(), of);
            world::CardMemory card;
            for (uint32_t h = 0; h < heaps->memoryHeapCount; ++h) {
                if (!(heaps->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
                card.budget += of[h].budget;
                card.in_use += of[h].usage;
                card.blocks += of[h].statistics.blockBytes;
                card.given  += of[h].statistics.allocationBytes;
            }
            card.things = s.live + s.dying;
            room = world::room_on_card(card);
        }
        if (view.budget) s.room = {};             // what somebody has set counts at once, and so does taking it back
        else             room   = s.room.see(room, t);
        if (t > s.ceiling_until) s.ceiling = UINT64_MAX;
        room = std::min(room, s.ceiling);
        if (room != s.budget) { s.budget = room; s.replan = true; }
    }

    // ---- what is wanted
    if (s.replan) {
        GWS_PROFILE_ZONE("models.plan");
        s.replan     = false;
        s.unsure     = false;
        s.planned    = true;
        s.next_fetch = 0;
        for (size_t i = 0; i < s.all.size(); ++i) {
            const Stream::One& o = s.all[i];
            NearFirst& w = s.where[i];
            w.there = s.card_has(o);
            w.bytes = s.weight(o);
        }
        // What is not known yet, or never will be, stands aside.
        std::vector<NearFirst> of = s.where;
        for (size_t i = 0; i < of.size(); ++i)
            if (const Step step = s.all[i].step; step == Step::Fresh || step == Step::Looking || step == Step::Failed)
                of[i] = NearFirst{};
        world::plan_near_first(of, s.budget, s.plan);
        s.missed = s.missed || !s.plan.fetch.empty();
        if (!s.plan.too_large.empty() && !s.too_large_said) {
            s.too_large_said = true;
            const Stream::One& o = s.all[s.plan.too_large.front()];
            spdlog::warn("[models] '{}' needs {:.0f} MB, and there are {:.0f} MB for all models: it is not shown{}", o.path, mb(s.weight(o)), mb(s.budget),
                         s.plan.too_large.size() > 1 ? ", nor are " + std::to_string(s.plan.too_large.size() - 1) + " more" : "");
        }
    }

    // ---- let go: what nobody has used for a while, and what there is no room for
    const auto let_go = [&](uint32_t nr) {
        Stream::One& o = s.all[nr];
        if (o.step != Step::There) return;
        const uint64_t bytes = s.weight(o);
        s.live  -= std::min(s.live, bytes);
        s.dying += bytes;
        Model& m = *o.model;
        s.gone.push_back({std::move(m.scene), {}, {}, bytes, s.frame});
        const auto box = m.box;
        m       = Model{};
        m.nr    = nr;
        m.box   = box;
        m.state = Model::State::Streamed;
        m.stamp = ++changes_;
        o.step  = Step::Known;
        s.where[nr].there = false;
    };
    size_t next_go = 0;
    const auto make_room = [&](uint64_t bytes) {
        while (s.live + bytes > s.budget && next_go < s.plan.go.size()) let_go(s.plan.go[next_go++]);
        return s.live + s.dying + bytes <= s.budget;
    };
    make_room(0);
    for (; next_go < s.plan.go.size(); ++next_go) {      // (those nobody uses come first)
        const uint32_t nr = s.plan.go[next_go];
        if (s.where[nr].distance < NearFirst::kNobody) break;
        if (t - s.all[nr].used >= view.patience) let_go(nr);
    }

    // ---- what the workers have put into staging memory goes to the card with this frame
    {
        GWS_PROFILE_ZONE("models.finish");
        const double until = now() + kPutTime;
        uint64_t     bytes = 0;
        for (size_t i = 0; i < s.putting.size();) {
            const uint32_t nr = s.putting[i];
            Stream::One&   o  = s.all[nr];
            if (o.put->state.load(std::memory_order_acquire) != Put::Done) { ++i; continue; }
            const uint64_t size = o.put->batch->bytes();
            if (bytes > 0 && (bytes + size > kPutBytes || now() > until)) break;
            bytes += size;
            s.putting.erase(s.putting.begin() + static_cast<std::ptrdiff_t>(i));
            const std::shared_ptr<Put> put = std::exchange(o.put, nullptr);
            Stream::Gone rest;
            rest.frame = s.frame;
            if (!put->ok) {
                s.live -= std::min(s.live, s.weight(o));
                put->give_up();
                o.step          = Step::Known;
                s.ceiling       = std::max<uint64_t>(std::min(s.ceiling, s.live + s.dying) / 10 * 9, 64ull << 20);
                s.ceiling_until = t + 30.0;
                s.looked_at_room = -1.0;
                spdlog::warn("[models] the graphics card had no memory for '{}' ({:.0f} MB): {:.0f} MB for all models for now", o.path, mb(o.bytes), mb(s.ceiling));
            } else if (!finish_scene(*put->model, view.pool, view.textures, *put->scene, rest.pictures)) {
                s.live -= std::min(s.live, s.weight(o));
                put->give_up();
                o.step = Step::Failed;
                fill(*o.model, nullptr);
                spdlog::error("[AssetMeshCache] '{}': its materials could not be made — the object keeps its primitive shape", o.path);
            } else {
                rest.staging = put->batch->record(cmd);
                s.gone.push_back(std::move(rest));
                o.step = Step::There;
                fill(*o.model, std::move(put->scene));
                o.model->state = Model::State::Streamed;
                s.where[nr].there = true;
                spdlog::debug("[AssetMeshCache] {}: {} draw items, {} meshes", o.path, o.model->scene->draw_items.size(), o.model->scene->meshes.size());
                continue;
            }
            s.replan = true;
        }
    }

    // ---- what is ready and has room is put into staging memory
    if (!s.ready.empty()) {
        std::sort(s.ready.begin(), s.ready.end(), [&](uint32_t a, uint32_t b) { return s.turn_of(a) < s.turn_of(b); });
        std::vector<uint32_t> wait;
        for (const uint32_t nr : s.ready) {
            Stream::One& o = s.all[nr];
            if (!s.wanted(nr)) {
                if (s.replan) { wait.push_back(nr); continue; }      // (it may weigh something else than the plan thought)
                o.ready.reset();                                     // the camera has gone elsewhere meanwhile
                o.step = Step::Known;
                continue;
            }
            // The next one does not go before it, even where it would fit.
            if (s.replan || !wait.empty() || !make_room(s.weight(o))) { wait.push_back(nr); continue; }
            o.step = Step::Putting;
            o.put  = std::make_shared<Put>();
            o.put->model = std::move(o.ready);
            o.put->batch = std::make_unique<UploadBatch>(view.device);
            s.live += s.weight(o);
            s.where[nr].there = true;
            s.putting.push_back(nr);
            tasks_->submit("Upload " + std::filesystem::path(utf8_path(o.disk)).filename().string(), [put = o.put, device = view.device](gws::tasks::TaskContext&) {
                int waiting = Put::Waiting;
                if (!put->state.compare_exchange_strong(waiting, Put::Working)) return;
                try {
                    put->ok = put_on_card(*put->model, device, *put->batch, *put->scene);
                    // The points and dots are in staging memory now. (A store of models in main
                    // memory, or on disk, would take them here, and after read_model().)
                    for (ReadyMesh& m : put->model->meshes) m = {};
                    for (ReadyPicture& p : put->model->pictures) p.data = {};
                } catch (const std::exception& e) {
                    spdlog::error("[models] {}", e.what());
                }
                put->state.store(Put::Done, std::memory_order_release);
            });
        }
        s.ready.swap(wait);
    }

    // ---- look at files, those of the nearest objects first
    if (s.fresh > 0 && s.looking < kLooks && !s.again) {
        std::vector<std::pair<float, uint32_t>> next;
        next.reserve(s.fresh);
        for (uint32_t i = 0; i < s.all.size(); ++i)
            if (s.all[i].step == Step::Fresh) next.emplace_back(s.where[i].distance, i);
        std::sort(next.begin(), next.end());
        for (size_t from = 0; from < next.size() && s.looking < kLooks; from += kLookAt) {
            auto looks = std::make_shared<std::vector<Look>>();
            for (size_t i = from; i < std::min(next.size(), from + kLookAt); ++i) {
                Stream::One& o = s.all[next[i].second];
                o.step = Step::Looking;
                --s.fresh;
                Look l;
                l.nr   = next[i].second;
                l.turn = o.turn;
                l.path = o.path;
                looks->push_back(std::move(l));
            }
            ++s.looking;
            tasks_->submit("Look at " + std::to_string(looks->size()) + " models",
                [looks](gws::tasks::TaskContext& ctx) {
                    for (Look& l : *looks) {
                        if (ctx.cancelled()) return;
                        l.disk = resolve_asset_path(l.path);
                        l.file = gws::assets::AssetWatcher::look(l.disk);
                        l.says = l.file.exists && kind_of_model(l.path) == ModelKind::Gltf && GltfLoader::peek(l.disk, l.header);
                    }
                },
                [this, looks, epoch = epoch_, life = s.life](const gws::tasks::TaskInfo&) {
                    if (epoch != epoch_ || !stream_ || life != stream_->life) return;
                    Stream& s = *stream_;
                    --s.looking;
                    for (Look& l : *looks) {
                        Stream::One& o = s.all[l.nr];
                        // Watched even when it cannot be read: a file that is mended or comes later is taken then.
                        if (watched_.insert(l.path).second)
                            watcher_.watch(l.disk, l.file, [this, key = l.path](const std::string&) { dirty_.push_back(key); });
                        if (l.turn != o.turn) continue;      // (somebody has asked anew, or nobody has)
                        o.disk = l.disk;
                        o.step = Step::Known;
                        // Without a header (OBJ, FBX, USD, cooked) the size of the file has to do until it was read once.
                        o.bytes     = l.says ? l.header.bytes : std::max<uint64_t>(l.file.size, 1);
                        o.triangles = l.says ? l.header.triangles : l.file.size / 128;
                        if (l.says) o.model->box = l.header.box;
                    }
                    s.replan = s.again = true;               // where they stand is known only now
                });
        }
    }

    // ---- and read the next ones
    for (; !s.replan && s.next_fetch < s.plan.fetch.size() && s.reading + s.ready.size() < kReads; ++s.next_fetch) {
        const uint32_t nr = s.plan.fetch[s.next_fetch];
        Stream::One&   o  = s.all[nr];
        if (o.step != Step::Known) continue;
        o.step = Step::Reading;
        ++s.reading;
        if (kind_of_model(o.disk) == ModelKind::Cooked) know_cooked_types();
        struct Read { std::shared_ptr<ReadyModel> model; std::string why; AABB box; };
        auto read = std::make_shared<Read>();
        tasks_->submit("Load " + std::filesystem::path(utf8_path(o.disk)).filename().string(),
            [read, disk = o.disk, textures = view.textures](gws::tasks::TaskContext& ctx) {
                ctx.set_progress(-1.0f, "reading");
                read->model = read_model(disk, textures, read->why);
                if (read->model) read->box = box_of(*read->model);
            },
            [this, read, nr, turn = o.turn, epoch = epoch_, life = s.life](const gws::tasks::TaskInfo& info) {
                if (epoch != epoch_ || !stream_ || life != stream_->life) return;
                Stream& s = *stream_;
                --s.reading;
                Stream::One& o = s.all[nr];
                if (turn != o.turn) return;                  // its file is another one by now
                if (info.state != gws::tasks::TaskState::Succeeded || !read->model) {
                    o.step = Step::Failed;
                    fill(*o.model, nullptr);
                    s.replan = true;
                    if (read->why.empty()) read->why = info.error;
                    spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {}){}{} — the object keeps its primitive shape",
                                  o.path, o.disk, why_not_read(o.disk), read->why.empty() ? "" : ": ", read->why);
                    return;
                }
                o.step       = Step::Ready;
                o.ready      = std::move(read->model);
                const uint64_t thought = s.weight(o);
                o.bytes      = o.ready->bytes_on_card();     // what it really is, from now on
                o.triangles  = o.ready->triangles();
                // While everything fits with room to spare, one more or less heavy changes nothing.
                s.plan.wanted_bytes += s.weight(o) - std::min(thought, s.weight(o));
                if (!s.plan.all_fit || s.plan.wanted_bytes > s.budget) s.replan = true;
                o.model->box = read->box;
                s.ready.push_back(nr);
            });
    }

    // ---- say when it is all there
    const auto near_there = [&](const Numbers& n) {
        spdlog::info("[models] the surroundings ({:.0f} m) are there: {:.1f} s after the scene was opened, {} models, {:.0f} MB on the graphics card",
                     kSurroundings, t - s.opened, n.there, mb(n.on_card));
    };
    if (!still_loading()) {
        if (s.missed && !s.all_said) {
            const Numbers n = numbers();
            if (!s.near_said) near_there(n);
            spdlog::info("[models] everything that is wanted is there: {:.1f} s after the scene was opened, {} of {} models, {:.0f} MB on the graphics card{}",
                         t - s.opened, n.there, n.in_use, mb(n.on_card),
                         n.all_fit ? "" : " (the rest is further than " + std::to_string(static_cast<int>(n.reach)) + " m and has no room)");
            s.near_said = s.all_said = true;
        }
    } else if (s.missed && !s.near_said && !surroundings_loading()) {
        s.near_said = true;
        near_there(numbers());
    }
}

bool AssetMeshCache::still_loading() const {
    if (reading_ > 0) return true;
    if (!streams_ || stream_->all.empty()) return false;
    const Stream& s = *stream_;
    return s.again || s.unsure || !s.planned || s.fresh + s.looking + s.reading > 0 || !s.ready.empty() || !s.putting.empty() ||
           std::any_of(s.plan.fetch.begin(), s.plan.fetch.end(), [&](uint32_t nr) { return s.all[nr].step == Stream::Step::Known; });
}

bool AssetMeshCache::surroundings_loading() const {
    if (!streams_) return still_loading();
    const Stream& s = *stream_;
    if (s.all.empty()) return false;
    if (s.again || s.unsure || !s.planned) return true;
    const auto near_by = [&](uint32_t nr) { return s.where[nr].distance <= kSurroundings; };
    for (uint32_t i = 0; i < s.all.size() && s.fresh + s.looking > 0; ++i)
        if ((s.all[i].step == Stream::Step::Fresh || s.all[i].step == Stream::Step::Looking) && near_by(i)) return true;
    const auto comes = [&](uint32_t nr) { return near_by(nr) && s.all[nr].step != Stream::Step::There && s.all[nr].step != Stream::Step::Failed; };
    return std::any_of(s.plan.fetch.begin(), s.plan.fetch.end(), comes) || std::any_of(s.putting.begin(), s.putting.end(), near_by) ||
           std::any_of(s.ready.begin(), s.ready.end(), near_by);
}

AssetMeshCache::Numbers AssetMeshCache::numbers() const {
    Numbers n;
    if (!streams_) return n;
    const Stream& s = *stream_;
    n.streams    = true;
    n.budget     = s.budget;
    n.wanted     = s.plan.wanted;
    n.reach      = s.plan.reach;
    n.all_fit    = s.plan.all_fit;
    n.on_the_way = s.reading + s.ready.size() + s.putting.size();
    for (size_t i = 0; i < s.all.size(); ++i) {
        n.there  += s.all[i].step == Stream::Step::There ? 1 : 0;
        n.in_use += s.where[i].distance < NearFirst::kSpare ? 1 : 0;
        n.on_card += s.all[i].step == Stream::Step::There ? s.all[i].bytes : 0;
    }
    return n;
}

}  // namespace schizo::editor
