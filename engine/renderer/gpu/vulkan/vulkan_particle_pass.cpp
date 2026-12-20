// ============================================================================
// VulkanParticlePass — see vulkan_particle_pass.h.
// ============================================================================
#include "vulkan_particle_pass.h"

#include "vulkan_device.h"
#include "vulkan_shader_registry.h"
#include "vulkan_texture.h"
#include "particle_spirv.h"   // precompiled fallback: runtime GLSL is unavailable in this build

#include <spdlog/spdlog.h>
#include <stb_image.h>

#include <algorithm>

#include <cstdint>
#include <cstring>
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

namespace {

// Billboards arrive already in world space with their colour baked in, so the
// vertex stage is a transform and nothing else. Deliberately: the CPU
// simulation owns particle behaviour, and duplicating any of it here would give
// two places to change when behaviour changes.
constexpr const char* kVertSrc = R"(#version 450
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_color;
layout(location = 3) in vec2 in_extra;   // x: shape (+32: a strip), y: a per-particle seed
layout(location = 4) in vec4 in_tex;     // x: image + 1 (0 none), y: frame, z: columns, w: rows
layout(location = 5) in vec4 in_tex2;    // x: motion image + 1, y: its strength, z: frames, w: 1 looping

layout(push_constant) uniform Push { mat4 view_proj; vec4 params; vec4 sun; vec4 sun_color; } pc;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec2 v_extra;
layout(location = 3) flat out vec4 v_tex;
layout(location = 4) flat out vec4 v_tex2;

void main() {
    v_uv    = in_uv;
    v_color = in_color;
    v_extra = in_extra;
    v_tex   = in_tex;
    v_tex2  = in_tex2;
    gl_Position = pc.view_proj * vec4(in_pos, 1.0);
}
)";

// A soft radial falloff instead of a hard-edged quad. Without it every particle
// is a visible square, which is the single thing that makes a particle system
// look broken rather than stylised.
constexpr const char* kFragSrc = R"(#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec2 v_extra;
layout(location = 3) flat in vec4 v_tex;
layout(location = 4) flat in vec4 v_tex2;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D u_depth;   // the scene's depth (read-only this pass)
layout(set = 0, binding = 1) uniform sampler2D u_atlas;   // every effect image, packed (linear values)
layout(set = 0, binding = 2) uniform Rects { vec4 rect[128]; } u_rects;   // each image's place: u, v, width, height
// params: x, y the projection's [2][2] and [3][2] (depth -> distance), z 1 / soft distance, w 1 when depth is bound
// sun: xyz the direction sunlight travels, w 1 when set; sun_color: rgb its colour, a the ambient share
layout(push_constant) uniform Push { mat4 view_proj; vec4 params; vec4 sun; vec4 sun_color; } pc;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}
float fbm(vec2 p) {
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { s += a * vnoise(p); p = p * 2.03 + vec2(17.1, 9.2); a *= 0.5; }
    return s;
}
float dist(float z) { float den = z + pc.params.x; return pc.params.y / (abs(den) < 1e-7 ? 1e-7 : den); }   // depth -> distance along the view (any sign convention)

// A frame `k` of image `img`'s sheet at `uv` (0..1 in the frame, y down the image).
vec2 frame_uv(int img, float k, vec2 uv) {
    float cols = max(1.0, v_tex.z), rows = max(1.0, v_tex.w);
    vec2 cell = vec2(mod(k, cols), floor(k / cols));
    vec4 r = u_rects.rect[clamp(img, 0, 127)];
    return r.xy + (cell + clamp(uv, vec2(0.002), vec2(0.998))) / vec2(cols, rows) * r.zw;
}
vec4 sheet(int img, float k, vec2 uv, vec2 gx, vec2 gy) {
    return textureGrad(u_atlas, frame_uv(img, k, uv), gx, gy);
}

void main() {
    bool  strip = v_extra.x > 31.5;       // a ribbon or a trail: x across it, y along it
    float kindf = strip ? v_extra.x - 32.0 : v_extra.x;
    vec2  d = strip ? vec2(v_uv.x * 2.0 - 1.0, fract(v_uv.y) * 2.0 - 1.0) : v_uv * 2.0 - 1.0;
    float r = strip ? d.x * d.x : dot(d, d);
    int   kind0 = int(kindf + 0.5);
    int   img = int(v_tex.x + 0.5) - 1;
    if (!strip && img < 0 && r > 1.0 && kind0 != 8 && kind0 != 10) discard;   // outside the disc: no square corners
    float shape;
    vec3  tint = vec3(1.0);               // shading on its colour (an orb's light, fire's heat)
    int   kind = kind0;
    float seed = v_extra.y;
    if (kind == 1) {
        // Glow: a hot core fading out smoothly (fire, flashes, sparks of light).
        shape = (exp(-r * 4.0) - 0.0183) / 0.9817;
    } else if (kind == 2) {
        // Smoke and dust: a ragged puff, turned by its seed, so neighbours
        // merge into a cloud instead of reading as separate discs.
        float a = seed * 6.2831853;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float n = fbm(q * 1.9 + seed * 41.0);
        float body = smoothstep(1.0, 0.15, r);
        shape = body * smoothstep(0.2, 0.75, n * 0.9 + body * 0.45);
        if (v_color.a < 0.0 && pc.sun.w > 0.5) {
            // Lit by the sun: a puffy normal from the disc and its noise, light on the
            // side facing the sun, the ambient share in its shadow, a little
            // light passing through thin edges.
            float nb = fbm(q * 3.1 + seed * 13.0);
            vec3 nrm = normalize(vec3(d * 0.9 + (vec2(n, nb) - 0.5) * 0.8, sqrt(max(0.0, 1.0 - r)) + 0.25));
            vec3 to_sun = normalize(-pc.sun.xyz);
            vec3 vs = normalize(vec3(dot(to_sun, vec3(1.0, 0.0, 0.0)), to_sun.y, 0.6));
            float lit = max(0.0, dot(nrm, vs));
            float through = (1.0 - body) * 0.35;
            tint = pc.sun_color.a + pc.sun_color.rgb * (lit * 0.85 + through);
        }
    } else if (kind == 3) {
        // Orb: a ball -- a clean round edge and light on it. Giving light it is
        // brightest at its middle (a sun, an energy orb); covering, it is lit from
        // above like a solid sphere.
        float nz = sqrt(1.0 - r);
        float edge = smoothstep(1.0, 0.86, r);
        float swirl = fbm(d * 2.6 + seed * 37.0);
        if (v_color.a >= 0.0) {
            shape = edge * (0.3 + 0.7 * nz) * (0.8 + 0.4 * swirl);
        } else {
            shape = edge;
            float l = max(0.0, dot(vec3(d.x, d.y, nz), normalize(vec3(-0.35, 0.65, 0.68))));
            tint = vec3(0.4 + 0.8 * l) * (0.85 + 0.3 * swirl);
        }
    } else if (kind == 4) {
        // Shell: a hollow sphere, bright at its rim (a shockwave, a bubble, a shield).
        float nz = sqrt(1.0 - r);
        float edge = smoothstep(1.0, 0.94, r);
        float ripple = 0.85 + 0.3 * fbm(d * 3.0 + seed * 23.0);
        shape = edge * (pow(1.0 - nz, 2.5) * 1.1 + 0.06) * ripple;
    } else if (kind == 5) {
        // Fire: a flame -- upright (not turned by its seed), thinning into ragged
        // tongues towards its top, turbulent inside: hot streaks, darker edges.
        float n = fbm(vec2(d.x * 2.2, d.y * 1.3 - seed * 9.0) + seed * 31.0);
        float n2 = fbm(d * 4.7 + seed * 17.0);
        float taper = r + max(d.y, 0.0) * 0.55 * (1.2 - n);
        float body = smoothstep(1.0, 0.05, taper);
        shape = body * smoothstep(0.32, 0.78, n * 0.9 + body * 0.42);
        tint = vec3(0.5 + 1.0 * n2 * body);
    } else if (kind == 6) {
        // Ring: a thin ring with a faint fill (flat on the ground: a shockwave).
        float rr = sqrt(r);
        float x = (rr - 0.86) / 0.07;
        shape = exp(-x * x) + 0.08 * (1.0 - r);
    } else if (kind == 7) {
        // Flare: a hot point with a four-armed star (a glint, a sparkle, a lens flare).
        float a = seed * 1.5708;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float arms = exp(-abs(q.x) * 28.0) * (1.0 - abs(q.y)) + exp(-abs(q.y) * 28.0) * (1.0 - abs(q.x));
        shape = exp(-r * 18.0) + 0.55 * arms * (1.0 - r);
    } else if (kind == 8) {
        // Lightning: a jagged, crackling line along the quad (with `streak`: along
        // its motion), a bright core in a faint glow, different every particle.
        float y = d.y * 0.5 + 0.5;
        float off = (fbm(vec2(y * 5.0, seed * 53.0)) - 0.5) * 0.9 + (vnoise(vec2(y * 23.0, seed * 7.0)) - 0.5) * 0.25;
        float x = abs(d.x - off);
        float ends = smoothstep(0.0, 0.08, y) * smoothstep(1.0, 0.92, y);
        shape = (exp(-x * 45.0) * 1.4 + exp(-x * 14.0) * 0.2) * ends * (1.0 - d.x * d.x);
    } else if (kind == 9) {
        // Shard: a crisp crystal -- a long diamond with a lit facet and a dark one
        // (ice, glass, gems), turned by its seed.
        float a = seed * 6.2831853;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float k = abs(q.x) * 2.2 + abs(q.y);
        shape = smoothstep(1.0, 0.9, k);
        tint = vec3(q.x > 0.0 ? 1.25 : 0.6) * (0.85 + 0.3 * (1.0 - k));
    } else if (kind == 10) {
        // Wisp: a thin, wavering tendril (magic, steam, spirit trails).
        float y = d.y * 0.5 + 0.5;
        float wave = sin(y * 7.0 + seed * 40.0) * 0.25 + (fbm(vec2(y * 3.0, seed * 19.0)) - 0.5) * 0.5;
        float x = abs(d.x - wave * (1.0 - abs(d.y)));
        shape = exp(-x * x * 26.0) * (1.0 - d.y * d.y) * (1.0 - d.x * d.x) * (0.75 + 0.5 * fbm(d * 3.3 + seed * 11.0));
    } else {
        float f = 1.0 - r;
        shape = f * f;                    // the soft disc
    }
    if (img >= 0) {
        // An image: this frame of its sheet, blended into the next. With a motion
        // sheet, each frame is pushed along its motion towards the moment between
        // them, so few frames still move smoothly.
        vec2 uv = vec2(v_uv.x, 1.0 - (strip ? fract(v_uv.y) : v_uv.y));
        float frames = max(1.0, v_tex2.z);
        float f = v_tex.y, f0 = floor(f), t = f - f0;
        float f1 = v_tex2.w > 0.5 ? mod(f0 + 1.0, frames) : min(f0 + 1.0, frames - 1.0);
        vec4 rr = u_rects.rect[clamp(img, 0, 127)];
        vec2 scale = rr.zw / vec2(max(1.0, v_tex.z), max(1.0, v_tex.w));
        vec2 cont = v_uv * scale;   // unwrapped: no mip seam where tiles wrap
        vec2 gx = dFdx(cont), gy = dFdy(cont);
        int mimg = int(v_tex2.x + 0.5) - 1;
        vec2 u0 = uv, u1 = uv;
        if (mimg >= 0) {
            vec2 m0 = sheet(mimg, f0, uv, gx, gy).rg * 2.0 - 1.0;
            vec2 m1 = sheet(mimg, f1, uv, gx, gy).rg * 2.0 - 1.0;
            u0 = uv - m0 * t * v_tex2.y;
            u1 = uv + m1 * (1.0 - t) * v_tex2.y;
        }
        vec4 c = mix(sheet(img, f0, u0, gx, gy), sheet(img, f1, u1, gx, gy), t);
        shape = c.a * (strip ? 1.0 : smoothstep(1.0, 0.98, max(abs(d.x), abs(d.y))));
        tint = pow(c.rgb, vec3(2.2));     // the atlas holds sRGB colours in a linear image
    }
    // Soft where it meets the scene: no hard line where smoke sinks into the ground.
    if (pc.params.w > 0.5) {
        float scene = dist(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r);
        float me = dist(gl_FragCoord.z);
        shape *= clamp((scene - me) * pc.params.z, 0.0, 1.0);
    }
    // Premultiplied, blended (ONE, ONE_MINUS_SRC_ALPHA). Alpha above zero adds
    // light (fire, sparks: nothing behind is covered); alpha below zero covers
    // what is behind by that much (smoke, dust).
    float cov = abs(v_color.a) * shape;
    out_color = vec4(v_color.rgb * tint * cov, v_color.a < 0.0 ? cov : 0.0);
}
)";

}  // namespace

std::unique_ptr<VulkanParticlePass> VulkanParticlePass::create(
    VulkanDevice* device, VkImageView hdr_color_view, VkFormat hdr_format,
    VkImageView depth_view, VkFormat depth_format, uint32_t width, uint32_t height) {
    GWS_PROFILE_ZONE("VulkanParticlePass::create");
    auto p = std::unique_ptr<VulkanParticlePass>(new VulkanParticlePass());
    if (!p->init(device, hdr_color_view, hdr_format, depth_view, depth_format, width, height))
        return nullptr;
    return p;
}

VulkanParticlePass::~VulkanParticlePass() {
    if (vk_ == VK_NULL_HANDLE) return;
    for (Slot& s : slots_) {
        if (s.vbo_mapped) { vkUnmapMemory(vk_, s.vbo_memory); s.vbo_mapped = nullptr; }
        if (s.vbo)        vkDestroyBuffer(vk_, s.vbo, nullptr);
        if (s.vbo_memory) vkFreeMemory(vk_, s.vbo_memory, nullptr);
        if (s.ibo_mapped) { vkUnmapMemory(vk_, s.ibo_memory); s.ibo_mapped = nullptr; }
        if (s.ibo)        vkDestroyBuffer(vk_, s.ibo, nullptr);
        if (s.ibo_memory) vkFreeMemory(vk_, s.ibo_memory, nullptr);
        s = Slot{};
    }
    if (pipeline_)        vkDestroyPipeline(vk_, pipeline_, nullptr);
    if (pipeline_layout_) vkDestroyPipelineLayout(vk_, pipeline_layout_, nullptr);
    atlas_.reset();
    if (rects_mapped_)    { vkUnmapMemory(vk_, rects_memory_); rects_mapped_ = nullptr; }
    if (rects_)           vkDestroyBuffer(vk_, rects_, nullptr);
    if (rects_memory_)    vkFreeMemory(vk_, rects_memory_, nullptr);
    if (depth_pool_)      vkDestroyDescriptorPool(vk_, depth_pool_, nullptr);
    if (depth_dsl_)       vkDestroyDescriptorSetLayout(vk_, depth_dsl_, nullptr);
    if (depth_sampler_)   vkDestroySampler(vk_, depth_sampler_, nullptr);
    if (framebuffer_)     vkDestroyFramebuffer(vk_, framebuffer_, nullptr);
    if (render_pass_)     vkDestroyRenderPass(vk_, render_pass_, nullptr);
    shader_registry_.reset();
}

bool VulkanParticlePass::init(VulkanDevice* device, VkImageView hdr_color_view,
                              VkFormat hdr_format, VkImageView depth_view,
                              VkFormat depth_format, uint32_t width, uint32_t height) {
    if (!device || hdr_color_view == VK_NULL_HANDLE || depth_view == VK_NULL_HANDLE) {
        spdlog::error("[Particles] init: missing device or attachment views");
        return false;
    }
    device_ = device;
    vk_     = device->get_device();
    width_  = width;
    height_ = height;

    shader_registry_ = std::make_unique<VulkanShaderRegistry>();
    if (!shader_registry_->initialize(device_)) {
        spdlog::error("[Particles] shader registry init failed");
        return false;
    }
    if (!create_render_pass(hdr_format, depth_format)) return false;
    if (!create_framebuffer(hdr_color_view, depth_view)) return false;
    if (!create_depth_descriptor(depth_view)) return false;
    if (!create_pipeline()) return false;

    spdlog::info("[Particles] GPU billboard pass ready ({}x{})", width_, height_);
    return true;
}

bool VulkanParticlePass::create_render_pass(VkFormat hdr_format, VkFormat depth_format) {
    // Colour LOADs what Transparent composited -- this pass adds to the image,
    // it does not own it. Clearing here would erase the entire scene, which is
    // the loudest possible version of getting this wrong.
    VkAttachmentDescription color{};
    color.format         = hdr_format;
    color.samples        = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    // The layouts the neighbours use, before and after: the transparent
    // composite leaves the HDR image SHADER_READ_ONLY (post-processing samples
    // it so), and the G-buffer leaves depth DEPTH_STENCIL_READ_ONLY (and the
    // transparent pass keeps it there). Declaring ATTACHMENT layouts here
    // (as before 0.8.46) did not match what the neighbours leave, and left
    // both images in attachment layouts for the passes after this one, which
    // sample them (three validation errors whenever particles were drawn).
    color.initialLayout  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    color.finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // Depth is read-only: LOAD it, and STORE_OP_NONE would be ideal but STORE
    // is portable and harmless since nothing writes it.
    VkAttachmentDescription depth{};
    depth.format         = depth_format;
    depth.samples        = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    depth.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    depth.finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    // Read-only for the pass: tested against AND sampled (soft particles) --
    // allowed together in this layout, never in the writable one.
    VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};

    VkSubpassDescription sub{};
    sub.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount    = 1;
    sub.pColorAttachments       = &color_ref;
    sub.pDepthStencilAttachment = &depth_ref;

    // Wait for the transparent composite's colour writes before blending on
    // top of them.
    VkSubpassDependency dep{};
    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass    = 0;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    // And hand the blended image to what samples it next (post-processing,
    // fragment or compute).
    VkSubpassDependency out{};
    out.srcSubpass    = 0;
    out.dstSubpass    = VK_SUBPASS_EXTERNAL;
    out.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    out.dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    out.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    out.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    const VkAttachmentDescription attachments[2] = {color, depth};
    const VkSubpassDependency     deps[2] = {dep, out};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 2;
    rp.pAttachments    = attachments;
    rp.subpassCount    = 1;
    rp.pSubpasses      = &sub;
    rp.dependencyCount = 2;
    rp.pDependencies   = deps;

    if (vkCreateRenderPass(vk_, &rp, nullptr, &render_pass_) != VK_SUCCESS) {
        spdlog::error("[Particles] vkCreateRenderPass failed");
        return false;
    }
    return true;
}

void VulkanParticlePass::resize(VkImageView hdr_color_view, VkImageView depth_view,
                                uint32_t width, uint32_t height) {
    if (vk_ == VK_NULL_HANDLE || render_pass_ == VK_NULL_HANDLE) return;
    if (framebuffer_) { vkDestroyFramebuffer(vk_, framebuffer_, nullptr); framebuffer_ = VK_NULL_HANDLE; }
    width_  = width;
    height_ = height;
    create_framebuffer(hdr_color_view, depth_view);
    write_depth_descriptor(depth_view);
}

bool VulkanParticlePass::create_framebuffer(VkImageView hdr_color_view, VkImageView depth_view) {
    const VkImageView views[2] = {hdr_color_view, depth_view};
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = render_pass_;
    fb.attachmentCount = 2;
    fb.pAttachments    = views;
    fb.width           = width_;
    fb.height          = height_;
    fb.layers          = 1;
    if (vkCreateFramebuffer(vk_, &fb, nullptr, &framebuffer_) != VK_SUCCESS) {
        spdlog::error("[Particles] vkCreateFramebuffer failed");
        return false;
    }
    return true;
}

static bool make_mapped_buffer(VkDevice vk, VkPhysicalDevice pdev, VkBufferUsageFlags usage, size_t bytes,
                               VkBuffer& out_buf, VkDeviceMemory& out_mem, void*& out_mapped);

bool VulkanParticlePass::create_depth_descriptor(VkImageView depth_view) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_NEAREST;
    si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk_, &si, nullptr, &depth_sampler_) != VK_SUCCESS) return false;
    // 0: the scene's depth; 1: the effects' image atlas; 2: where each image sits in it.
    VkDescriptorSetLayoutBinding b[3]{};
    for (uint32_t i = 0; i < 3; ++i) {
        b[i].binding = i;
        b[i].descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(vk_, &li, nullptr, &depth_dsl_) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    if (vkCreateDescriptorPool(vk_, &pi, nullptr, &depth_pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = depth_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &depth_dsl_;
    if (vkAllocateDescriptorSets(vk_, &ai, &depth_set_) != VK_SUCCESS) return false;
    write_depth_descriptor(depth_view);
    // No images yet: a white texel and empty places, so the set is always complete.
    if (!make_mapped_buffer(vk_, device_->get_physical_device(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                            kMaxImages * sizeof(glm::vec4), rects_, rects_memory_, rects_mapped_)) return false;
    std::memset(rects_mapped_, 0, kMaxImages * sizeof(glm::vec4));
    atlas_ = Texture::create_default_white(device_);
    if (!atlas_) return false;
    write_atlas_descriptor();
    return true;
}

void VulkanParticlePass::write_atlas_descriptor() {
    VkDescriptorImageInfo ii{};
    ii.sampler = atlas_->sampler();
    ii.imageView = atlas_->view();
    ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo bi{rects_, 0, kMaxImages * sizeof(glm::vec4)};
    VkWriteDescriptorSet w[2]{};
    w[0].sType = w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstSet = w[1].dstSet = depth_set_;
    w[0].dstBinding = 1;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[0].pImageInfo = &ii;
    w[1].dstBinding = 2;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[1].pBufferInfo = &bi;
    vkUpdateDescriptorSets(vk_, 2, w, 0, nullptr);
}

size_t VulkanParticlePass::set_images(const std::vector<std::filesystem::path>& files) {
    // Decode each (missing or broken: a white square in its place, and a warning),
    // pad it by 4 texels of its own edge (mips do not bleed into neighbours), and
    // pack them in rows, tallest first, into one image up to 4096 wide.
    struct Img { int w = 1, h = 1; std::vector<uint8_t> px; size_t index = 0; int x = 0, y = 0; };
    std::vector<Img> imgs;
    size_t loaded = 0;
    for (size_t i = 0; i < files.size() && i < kMaxImages; ++i) {
        Img im;
        im.index = i;
        int w = 0, h = 0, n = 0;
        if (stbi_uc* data = stbi_load(files[i].string().c_str(), &w, &h, &n, 4)) {
            im.w = w; im.h = h;
            im.px.assign(data, data + static_cast<size_t>(w) * h * 4);
            stbi_image_free(data);
            ++loaded;
        } else {
            spdlog::warn("[Particles] effect image not loaded: {}", files[i].string());
            im.px.assign(4, 255);
        }
        imgs.push_back(std::move(im));
    }
    constexpr int kPad = 4, kWidth = 4096;
    std::vector<size_t> order(imgs.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return imgs[a].h > imgs[b].h; });
    int x = 0, y = 0, row = 0, width = 1;
    for (size_t k : order) {
        Img& im = imgs[k];
        const int w = std::min(im.w, kWidth - 2 * kPad) + 2 * kPad, h = im.h + 2 * kPad;
        if (x + w > kWidth) { x = 0; y += row; row = 0; }
        im.x = x + kPad; im.y = y + kPad;
        x += w; row = std::max(row, h); width = std::max(width, x);
    }
    const int height = std::max(1, y + row);
    std::vector<uint8_t> atlas(static_cast<size_t>(width) * height * 4, 0);
    std::vector<glm::vec4> rects(kMaxImages, glm::vec4(0.0f));
    for (const Img& im : imgs) {
        const int iw = std::min(im.w, kWidth - 2 * kPad);
        for (int yy = -kPad; yy < im.h + kPad; ++yy)
            for (int xx = -kPad; xx < iw + kPad; ++xx) {
                const int sx = std::clamp(xx, 0, iw - 1), sy = std::clamp(yy, 0, im.h - 1);
                const uint8_t* src = &im.px[(static_cast<size_t>(sy) * im.w + sx) * 4];
                uint8_t* dst = &atlas[(static_cast<size_t>(im.y + yy) * width + (im.x + xx)) * 4];
                std::memcpy(dst, src, 4);
            }
        rects[im.index] = glm::vec4(static_cast<float>(im.x) / width, static_cast<float>(im.y) / height,
                                    static_cast<float>(iw) / width, static_cast<float>(im.h) / height);
    }
    auto tex = Texture::create_from_pixels(device_, atlas.data(), static_cast<uint32_t>(width),
                                           static_cast<uint32_t>(height), false, true);
    if (!tex) {
        spdlog::error("[Particles] effect image atlas upload failed ({}x{})", width, height);
        return 0;
    }
    atlas_ = std::move(tex);
    std::memcpy(rects_mapped_, rects.data(), kMaxImages * sizeof(glm::vec4));
    write_atlas_descriptor();
    spdlog::info("[Particles] effect images: {} of {} loaded into a {}x{} atlas", loaded, files.size(), width, height);
    return loaded;
}

void VulkanParticlePass::write_depth_descriptor(VkImageView depth_view) {
    if (depth_set_ == VK_NULL_HANDLE || depth_view == VK_NULL_HANDLE) return;
    VkDescriptorImageInfo ii{};
    ii.sampler = depth_sampler_;
    ii.imageView = depth_view;
    ii.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = depth_set_;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(vk_, 1, &w, 0, nullptr);
}

bool VulkanParticlePass::create_pipeline() {
    // Runtime glslang is NOT available in this build -- the registry says so at
    // startup and every other pass takes the same path. The GLSL above is the
    // readable source of truth; the SPIR-V header beside it is what actually
    // loads. Regenerate with tools/spv_to_header.py after editing either.
    auto vs = shader_registry_->compile_glsl(kVertSrc, ShaderStage::Vertex,   "particle.vert");
    if (!vs) vs = shader_registry_->create_from_spirv(kParticleVertSpv, kParticleVertSpv_size,
                                                      ShaderStage::Vertex, "particle.vert");
    auto fs = shader_registry_->compile_glsl(kFragSrc, ShaderStage::Fragment, "particle.frag");
    if (!fs) fs = shader_registry_->create_from_spirv(kParticleFragSpv, kParticleFragSpv_size,
                                                      ShaderStage::Fragment, "particle.frag");
    if (!vs || !fs) {
        spdlog::error("[Particles] shader load failed (GLSL and SPIR-V fallback both)");
        return false;
    }

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset     = 0;
    pcr.size       = sizeof(glm::mat4) + 3 * sizeof(glm::vec4);   // view_proj + soft-particle params + sun

    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &depth_dsl_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &pcr;
    if (vkCreatePipelineLayout(vk_, &pl, nullptr, &pipeline_layout_) != VK_SUCCESS) {
        spdlog::error("[Particles] vkCreatePipelineLayout failed");
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs->handle;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs->handle;
    stages[1].pName  = "main";

    VkVertexInputBindingDescription bind{};
    bind.binding   = 0;
    bind.stride    = sizeof(schizo::vfx::BillboardVertex);
    bind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attrs[6]{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(schizo::vfx::BillboardVertex, pos)};
    attrs[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(schizo::vfx::BillboardVertex, uv)};
    attrs[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(schizo::vfx::BillboardVertex, color)};
    attrs[3] = {3, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(schizo::vfx::BillboardVertex, extra)};
    attrs[4] = {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(schizo::vfx::BillboardVertex, tex)};
    attrs[5] = {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(schizo::vfx::BillboardVertex, tex2)};

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &bind;
    vi.vertexAttributeDescriptionCount = 6;
    vi.pVertexAttributeDescriptions    = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    // No culling. Billboards are built to face the camera, but the winding
    // depends on the camera basis -- and this codebase already has mixed
    // CW/CCW winding, so culling here would drop half the particles depending
    // on which way you were looking.
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // Test against the scene, never write. Writing depth would make whichever
    // quad drew first occlude the ones behind it, which reads as flickering
    // squares rather than as a depth bug.
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = VK_FALSE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

    // Premultiplied-ish additive: src alpha in, destination kept. Particles
    // brighten what is behind them and never darken it.
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable         = VK_TRUE;
    // Premultiplied: the shader writes colour x coverage, and an alpha that
    // is 0 for light-adding particles (pure add) or the coverage for smoke.
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp        = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.alphaBlendOp        = VK_BLEND_OP_ADD;
    cba.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments    = &cba;

    const VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates    = dyn_states;

    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount          = 2;
    gp.pStages             = stages;
    gp.pVertexInputState   = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState      = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState   = &ms;
    gp.pDepthStencilState  = &ds;
    gp.pColorBlendState    = &cb;
    gp.pDynamicState       = &dyn;
    gp.layout              = pipeline_layout_;
    gp.renderPass          = render_pass_;
    gp.subpass             = 0;

    if (vkCreateGraphicsPipelines(vk_, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline_) != VK_SUCCESS) {
        spdlog::error("[Particles] vkCreateGraphicsPipelines failed");
        return false;
    }
    return true;
}

// Allocate a host-visible, host-coherent buffer and leave it mapped.
// Shared by the vertex and index paths so the memory-type search exists once.
static bool make_mapped_buffer(VkDevice vk, VkPhysicalDevice pdev,
                               VkBufferUsageFlags usage, size_t bytes,
                               VkBuffer& out_buf, VkDeviceMemory& out_mem,
                               void*& out_mapped) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size        = bytes;
    bi.usage       = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &out_buf) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, out_buf, &req);

    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(pdev, &mp);

    const VkMemoryPropertyFlags want =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type_index = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & want) == want) { type_index = i; break; }
    if (type_index == UINT32_MAX) return false;

    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = type_index;
    if (vkAllocateMemory(vk, &ai, nullptr, &out_mem) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk, out_buf, out_mem, 0);
    return vkMapMemory(vk, out_mem, 0, bytes, 0, &out_mapped) == VK_SUCCESS;
}

// Two triangles per quad, from the four corners build_billboards emits.
//
// This is the bug that a "it drew something" check misses entirely. The
// simulation emits FOUR corner vertices per particle and no indices; drawing
// them as a triangle list stitches triangles across DIFFERENT particles, which
// passes validation, reports a healthy vertex count, and renders garbage. The
// log gave it away -- the counts were multiples of four, not six.
//
// Corner order from build_billboards is c0(0,0) c1(1,0) c2(1,1) c3(0,1), so the
// two triangles are 0-1-2 and 0-2-3.
bool VulkanParticlePass::ensure_index_capacity(Slot& s, uint32_t quads) {
    if (quads <= s.ibo_quads && s.ibo != VK_NULL_HANDLE) return true;

    const uint32_t want_quads = quads + quads / 2 + 256;
    const size_t   bytes      = size_t(want_quads) * 6 * sizeof(uint32_t);

    if (s.ibo_mapped) { vkUnmapMemory(vk_, s.ibo_memory); s.ibo_mapped = nullptr; }
    if (s.ibo)        { vkDestroyBuffer(vk_, s.ibo, nullptr); s.ibo = VK_NULL_HANDLE; }
    if (s.ibo_memory) { vkFreeMemory(vk_, s.ibo_memory, nullptr); s.ibo_memory = VK_NULL_HANDLE; }

    if (!make_mapped_buffer(vk_, device_->get_physical_device(),
                            VK_BUFFER_USAGE_INDEX_BUFFER_BIT, bytes,
                            s.ibo, s.ibo_memory, s.ibo_mapped)) {
        spdlog::error("[Particles] index buffer allocation failed ({} quads)", want_quads);
        return false;
    }

    // The pattern is fixed, so it is written once on growth rather than every
    // frame -- particle counts change constantly and this never does.
    uint32_t* idx = static_cast<uint32_t*>(s.ibo_mapped);
    for (uint32_t q = 0; q < want_quads; ++q) {
        const uint32_t base = q * 4;
        idx[q * 6 + 0] = base + 0;
        idx[q * 6 + 1] = base + 1;
        idx[q * 6 + 2] = base + 2;
        idx[q * 6 + 3] = base + 0;
        idx[q * 6 + 4] = base + 2;
        idx[q * 6 + 5] = base + 3;
    }
    s.ibo_quads = want_quads;
    return true;
}

bool VulkanParticlePass::ensure_vertex_capacity(Slot& s, size_t bytes) {
    if (bytes <= s.vbo_bytes) return true;

    // Grow generously and stay mapped. Particle counts fluctuate every frame;
    // reallocating on each small increase would churn device memory during
    // exactly the frames that are already the most expensive.
    const size_t want = bytes + bytes / 2 + 4096;

    if (s.vbo_mapped) { vkUnmapMemory(vk_, s.vbo_memory); s.vbo_mapped = nullptr; }
    if (s.vbo)        { vkDestroyBuffer(vk_, s.vbo, nullptr); s.vbo = VK_NULL_HANDLE; }
    if (s.vbo_memory) { vkFreeMemory(vk_, s.vbo_memory, nullptr); s.vbo_memory = VK_NULL_HANDLE; }

    if (!make_mapped_buffer(vk_, device_->get_physical_device(),
                            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, want,
                            s.vbo, s.vbo_memory, s.vbo_mapped)) {
        spdlog::error("[Particles] vertex buffer allocation failed ({} bytes)", want);
        return false;
    }

    s.vbo_bytes = want;
    return true;
}

void VulkanParticlePass::execute(VkCommandBuffer cmd,
                                 const std::vector<schizo::vfx::BillboardVertex>& verts,
                                 const glm::mat4& view_proj, const glm::mat4& proj) {
    last_vertex_count_ = 0;
    last_index_count_  = 0;
    draw_calls_        = 0;

    if (cmd == VK_NULL_HANDLE || pipeline_ == VK_NULL_HANDLE) return;
    if (verts.empty()) return;                     // nothing to draw: no pass at all

    // Four corners per particle. A partial quad would index past the end of the
    // vertex buffer, so the remainder is dropped rather than trusted.
    const uint32_t quads = static_cast<uint32_t>(verts.size() / 4);
    if (quads == 0) return;

    const size_t bytes = verts.size() * sizeof(schizo::vfx::BillboardVertex);
    Slot& slot = slots_[frame_++ % kRing];
    if (!ensure_vertex_capacity(slot, bytes)) return;
    if (!ensure_index_capacity(slot, quads)) return;
    std::memcpy(slot.vbo_mapped, verts.data(), bytes);

    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass        = render_pass_;
    rp.framebuffer       = framebuffer_;
    rp.renderArea.offset = {0, 0};
    rp.renderArea.extent = {width_, height_};
    rp.clearValueCount   = 0;                      // both attachments LOAD
    rp.pClearValues      = nullptr;
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{};
    vp.width    = static_cast<float>(width_);
    vp.height   = static_cast<float>(height_);
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D sc{};
    sc.extent = {width_, height_};
    vkCmdSetScissor(cmd, 0, 1, &sc);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    // Soft particles: the projection's depth terms turn a depth value into a
    // distance; they fade over half a metre where they meet the scene.
    struct { glm::mat4 vp; glm::vec4 params, sun, sun_color; } push{view_proj,
        glm::vec4(proj[2][2], proj[3][2], 2.0f, depth_set_ != VK_NULL_HANDLE ? 1.0f : 0.0f),
        glm::vec4(sun_dir_, sun_set_ ? 1.0f : 0.0f), glm::vec4(sun_color_, ambient_)};
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(push), &push);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1, &depth_set_, 0, nullptr);

    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &slot.vbo, &offset);
    vkCmdBindIndexBuffer(cmd, slot.ibo, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, quads * 6, 1, 0, 0, 0);

    vkCmdEndRenderPass(cmd);

    last_vertex_count_ = static_cast<uint32_t>(verts.size());
    last_index_count_  = quads * 6;
    draw_calls_        = 1;

    static uint32_t last_logged = UINT32_MAX;
    if (last_vertex_count_ != last_logged) {
        spdlog::info("[Particles] drew {} quads ({} vertices, {} indices)",
                     quads, last_vertex_count_, last_index_count_);
        last_logged = last_vertex_count_;
    }
}

}  // namespace gws::renderer::gpu
