// ============================================================================
// pbr_check -- the surface model's energy, on the CPU (0.9.2).
// ============================================================================
//
// engine/renderer/include/pbr_brdf.h mirrors tools/pbr_brdf.glsl, the model
// every lit pass includes. Here it is integrated over the hemisphere:
//
//   - the white furnace: under uniform white light a surface reflects at most
//     what it receives; a white metal with the multiple-scattering compensation
//     reflects all of it (a rough metal without it loses a large share -- the
//     reason for the compensation);
//   - a dielectric's diffuse and specular together stay within 1;
//   - the clearcoat and sheen layers add light without creating any;
//   - the BRDF is reciprocal (swapping light and eye changes nothing);
//   - the DFG table: its terms in range, the sheen albedo in [0, 1];
//   - the G-buffer's surface target packs and unpacks every model.
//
// Pure CPU: no GPU, no files.

#include "pbr_brdf.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace pbr = gws::renderer::pbr;

static int g_pass = 0, g_fail = 0;
static void check(const std::string& what, bool ok) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what.c_str());
    (ok ? g_pass : g_fail)++;
}

// The light a surface sends towards V under uniform white light from every direction:
// the direct response integrated over the hemisphere. Multiple importance sampling --
// half the samples from the GGX lobe (a sharp highlight is found), half cosine-weighted
// (the diffuse and the broad layers are), the balance heuristic between them.
static glm::vec3 furnace(const pbr::Surface& s, const glm::vec3& V, int n = 256) {
    const glm::vec2 dfg = pbr::integrate_specular(std::max(V.z, 1e-4f), s.roughness, 512);
    const float sheen_E = s.model == pbr::kSheen ? pbr::integrate_sheen(std::max(V.z, 1e-4f), s.sheen_roughness, 1024) : 0.0f;
    const float a = pbr::alpha(s.roughness);
    const int count = n * n / 2;
    auto pdf_ggx = [&](const glm::vec3& L) {
        const glm::vec3 H = glm::normalize(V + L);
        const float NoH = std::max(H.z, 0.0f), VoH = std::max(glm::dot(V, H), 1e-6f);
        return pbr::D_GGX(NoH, a) * NoH / (4.0f * VoH);
    };
    auto pdf_cos = [&](const glm::vec3& L) { return std::max(L.z, 0.0f) / pbr::kPi; };
    glm::vec3 sum(0.0f);
    for (int i = 0; i < count; ++i) {
        const float x1 = (i + 0.5f) / count, x2 = pbr::radical_inverse(static_cast<uint32_t>(i));
        const float phi = 2.0f * pbr::kPi * x1;
        // From the GGX lobe.
        {
            const float ct = std::sqrt((1.0f - x2) / (1.0f + (a * a - 1.0f) * x2)), st = std::sqrt(1.0f - ct * ct);
            const glm::vec3 H(std::cos(phi) * st, std::sin(phi) * st, ct);
            const glm::vec3 L = 2.0f * glm::dot(V, H) * H - V;
            if (L.z > 0.0f) sum += pbr::direct(s, V, L, dfg, sheen_E) / (0.5f * pdf_ggx(L) + 0.5f * pdf_cos(L)) * 0.5f;
        }
        // Cosine-weighted.
        {
            const float ct = std::sqrt(1.0f - x2), st = std::sqrt(x2);
            const glm::vec3 L(std::cos(phi) * st, std::sin(phi) * st, ct);
            if (L.z > 0.0f) sum += pbr::direct(s, V, L, dfg, sheen_E) / (0.5f * pdf_ggx(L) + 0.5f * pdf_cos(L)) * 0.5f;
        }
    }
    return sum / static_cast<float>(count);
}
static glm::vec3 view(float NoV) { return glm::vec3(std::sqrt(1.0f - NoV * NoV), 0.0f, NoV); }

int main() {
    std::printf("=== pbr_check ===\n\n");

    // ---- the DFG table ----
    {
        bool ok = true;
        float worst = 0.0f;
        for (float r : {0.05f, 0.3f, 0.6f, 1.0f})
            for (float nv : {0.1f, 0.5f, 1.0f}) {
                const glm::vec2 d = pbr::integrate_specular(nv, r);
                const float e = pbr::integrate_sheen(nv, r);
                ok = ok && d.x >= 0.0f && d.y >= 0.0f && d.x + d.y <= 1.02f && e >= 0.0f && e <= 1.0f;
                worst = std::max(worst, d.x + d.y);
            }
        // A smooth lobe reflects (nearly) everything it can; a rough one loses some to single scattering.
        const glm::vec2 smooth = pbr::integrate_specular(0.9f, 0.05f), rough = pbr::integrate_specular(0.9f, 1.0f);
        check("DFG table: scale and bias in range (sum <= 1), sheen albedo in [0, 1]", ok);
        check("DFG table: a smooth lobe keeps ~all its energy (" + std::to_string(smooth.x + smooth.y) +
                  "), a rough one loses some to single scattering (" + std::to_string(rough.x + rough.y) + ")",
              smooth.x + smooth.y > 0.97f && rough.x + rough.y < 0.85f);
    }

    // ---- the white furnace: a white metal ----
    {
        bool ok = true;
        std::string seen;
        for (float r : {0.1f, 0.5f, 1.0f}) {
            pbr::Surface s;
            s.albedo = glm::vec3(1.0f);
            s.metallic = 1.0f;
            s.roughness = r;
            const float e = furnace(s, view(0.7f)).g;
            seen += " " + std::to_string(e).substr(0, 5);
            ok = ok && e > 0.93f && e < 1.04f;
        }
        check("white furnace: a white metal reflects all the light it receives, rough or smooth (" + seen + " )", ok);
        // Without the compensation a rough metal loses a large share: what the compensation is for.
        pbr::Surface s;
        s.albedo = glm::vec3(1.0f); s.metallic = 1.0f; s.roughness = 1.0f;
        const glm::vec2 dfg = pbr::integrate_specular(0.7f, 1.0f);
        const float with = furnace(s, view(0.7f)).g;
        const float without = with / pbr::energy_comp(glm::vec3(1.0f), dfg).g;
        check("white furnace: without multiple scattering a rough white metal would keep only " + std::to_string(without).substr(0, 4),
              without < 0.85f && with > 0.93f);
    }

    // ---- a dielectric: diffuse + specular within 1 ----
    {
        bool ok = true;
        float worst = 0.0f;
        for (float r : {0.05f, 0.4f, 1.0f})
            for (float nv : {0.2f, 0.6f, 1.0f}) {
                pbr::Surface s;
                s.albedo = glm::vec3(1.0f); s.roughness = r; s.reflectance = 0.5f;
                const float e = furnace(s, view(nv), 192).g;
                worst = std::max(worst, e);
                ok = ok && e <= 1.02f && e > 0.8f;
            }
        check("white furnace: a white dielectric's diffuse and specular stay within 1 (most: " + std::to_string(worst).substr(0, 5) + ")", ok);
    }

    // ---- below F0 0.02 the reflection fades, grazing too ----
    {
        // Reflectance 0 (grass, leaves whose normals lean up): a black matte surface
        // reflects nothing, even at grazing angles where F90 = 1 would make it a mirror.
        pbr::Surface matte; matte.albedo = glm::vec3(0.0f); matte.roughness = 0.9f; matte.reflectance = 0.0f;
        pbr::Surface plain = matte; plain.reflectance = 0.5f;
        const glm::vec2 dfg = pbr::integrate_specular(0.05f, 0.9f);
        const glm::vec3 one(1.0f);
        const auto m = pbr::ambient(matte, view(0.05f), one, one, one, one, dfg, 0.0f, 1.0f);
        const auto p = pbr::ambient(plain, view(0.05f), one, one, one, one, dfg, 0.0f, 1.0f);
        check("reflectance 0 is matte: no grazing reflection (" + std::to_string(m.specular.g).substr(0, 5) +
                  "); reflectance 0.5 keeps its grazing sheen (" + std::to_string(p.specular.g).substr(0, 5) + ")",
              m.specular.g < 1e-4f && furnace(matte, view(0.1f), 128).g < 1e-4f && p.specular.g > 0.03f);
    }

    // ---- micro-shadowing ----
    check("micro-shadowing: an unoccluded material is untouched at any angle; an occluded one loses low light first",
          pbr::microshadow(0.05f, 1.0f) == 1.0f && pbr::microshadow(1.0f, 1.0f) == 1.0f &&
              pbr::microshadow(0.2f, 0.55f) < pbr::microshadow(0.9f, 0.55f) && pbr::microshadow(1.0f, 0.55f) > 0.5f);

    // ---- the layers ----
    {
        pbr::Surface base;
        base.albedo = glm::vec3(0.6f, 0.1f, 0.1f); base.roughness = 0.5f;
        pbr::Surface coat = base;
        coat.model = pbr::kClearcoat; coat.clearcoat = 1.0f; coat.clearcoat_roughness = 0.05f;
        bool ok = true;
        for (float nv : {0.2f, 0.7f, 1.0f}) {
            const float e = furnace(coat, view(nv), 192).g;
            ok = ok && e <= 1.02f;
        }
        pbr::Surface white_coat = coat;
        white_coat.albedo = glm::vec3(1.0f);
        const float e_white = furnace(white_coat, view(0.7f), 192).g;
        check("clearcoat: the coat over a red paint adds its reflection without creating light (white under it: " +
                  std::to_string(e_white).substr(0, 5) + ")",
              ok && e_white <= 1.03f);
        // The coat's reflection is there: at grazing angles the coated surface reflects more of a dark base.
        pbr::Surface dark = base; dark.albedo = glm::vec3(0.02f);
        pbr::Surface dark_coat = dark; dark_coat.model = pbr::kClearcoat; dark_coat.clearcoat = 1.0f; dark_coat.clearcoat_roughness = 0.1f;
        check("clearcoat: a black paint with a coat reflects more than without it",
              furnace(dark_coat, view(0.3f), 160).g > furnace(dark, view(0.3f), 160).g);

        pbr::Surface sheen = base;
        sheen.albedo = glm::vec3(1.0f);
        sheen.model = pbr::kSheen; sheen.sheen_color = glm::vec3(1.0f); sheen.sheen_roughness = 0.5f;
        bool sok = true;
        for (float nv : {0.2f, 0.7f, 1.0f}) sok = sok && furnace(sheen, view(nv), 192).g <= 1.05f;
        pbr::Surface velvet = base; velvet.albedo = glm::vec3(0.05f);
        velvet.model = pbr::kSheen; velvet.sheen_color = glm::vec3(0.8f, 0.2f, 0.3f); velvet.sheen_roughness = 0.6f;
        pbr::Surface plain = velvet; plain.model = pbr::kStandard;
        check("sheen: a white cloth with a white sheen does not create light; a dark velvet's sheen adds its colour at grazing",
              sok && furnace(velvet, view(0.2f), 160).r > furnace(plain, view(0.2f), 160).r);
    }

    // ---- reciprocity ----
    {
        pbr::Surface s;
        s.albedo = glm::vec3(0.8f, 0.5f, 0.3f); s.roughness = 0.35f; s.metallic = 0.3f;
        const glm::vec3 a = glm::normalize(glm::vec3(0.3f, 0.2f, 0.9f)), b = glm::normalize(glm::vec3(-0.5f, 0.1f, 0.6f));
        // Compare the BRDF itself (divide out NoL), with the same table value both ways.
        const glm::vec2 dfg(0.8f, 0.1f);
        const glm::vec3 ab = pbr::direct(s, a, b, dfg, 0.0f) / b.z;
        const glm::vec3 ba = pbr::direct(s, b, a, dfg, 0.0f) / a.z;
        check("reciprocity: swapping light and eye leaves the BRDF unchanged", glm::length(ab - ba) < 1e-4f * (1.0f + glm::length(ab)));
    }

    // ---- the image-based light ----
    {
        // A white metal under a uniform white sky reflects it all (specular), a white
        // dielectric reflects it all between its diffuse and specular, unoccluded.
        pbr::Surface metal; metal.albedo = glm::vec3(1.0f); metal.metallic = 1.0f; metal.roughness = 0.6f;
        const glm::vec3 V = view(0.7f);
        const glm::vec2 dfg = pbr::integrate_specular(0.7f, 0.6f);
        const glm::vec3 one(1.0f);
        const auto m = pbr::ambient(metal, V, one * pbr::kPi, one, one, one, dfg, 0.0f, 1.0f);
        pbr::Surface die; die.albedo = glm::vec3(1.0f); die.roughness = 0.6f;
        const auto d = pbr::ambient(die, V, one, one, one, one, dfg, 0.0f, 1.0f);
        // (irradiance is the cosine-weighted sum: a uniform sky of radiance 1 gives pi, divided
        //  by pi in the diffuse lobe -- the lighting pass's irradiance map is stored that way.)
        const float total_d = (d.diffuse + d.specular).g;
        check("image light: a white metal reflects a uniform white sky whole (" + std::to_string(m.specular.g).substr(0, 5) +
                  "), a white dielectric between diffuse and specular (" + std::to_string(total_d).substr(0, 5) + ")",
              std::abs(m.specular.g - 1.0f) < 0.04f && std::abs(total_d - 1.0f) < 0.05f);
        // Occlusion: diffuse light by the AO, a smooth surface's reflection a little less
        // (a crease still shows a glossy reflection of what is in front of it).
        pbr::Surface gloss; gloss.albedo = glm::vec3(1.0f); gloss.roughness = 0.1f;
        const glm::vec3 V9 = view(0.9f);
        const glm::vec2 dfg9 = pbr::integrate_specular(0.9f, 0.1f);
        const auto open = pbr::ambient(gloss, V9, one, one, one, one, dfg9, 0.0f, 1.0f);
        const auto occluded = pbr::ambient(gloss, V9, one, one, one, one, dfg9, 0.0f, 0.2f);
        check("image light: ambient occlusion darkens both; a smooth surface's reflection a little less than its diffuse light",
              std::abs(occluded.diffuse.g / open.diffuse.g - 0.2f) < 1e-3f && occluded.specular.g < open.specular.g &&
                  occluded.specular.g / open.specular.g > occluded.diffuse.g / open.diffuse.g);
    }

    // ---- the split and the reflection swap ----
    {
        bool ok = true;
        const glm::vec3 V = view(0.6f), L = glm::normalize(glm::vec3(-0.4f, 0.3f, 0.8f));
        const glm::vec2 dfg = pbr::integrate_specular(0.6f, 0.4f);
        for (uint32_t model : {pbr::kStandard, pbr::kClearcoat, pbr::kSheen}) {
            pbr::Surface s;
            s.albedo = glm::vec3(0.7f, 0.4f, 0.2f); s.roughness = 0.4f; s.metallic = 0.2f; s.model = model;
            s.clearcoat = 0.8f; s.clearcoat_roughness = 0.1f; s.sheen_color = glm::vec3(0.5f, 0.3f, 0.6f); s.sheen_roughness = 0.5f;
            glm::vec3 d, sp;
            pbr::direct_split(s, V, L, dfg, 0.3f, d, sp);
            ok = ok && glm::length(d + sp - pbr::direct(s, V, L, dfg, 0.3f)) < 1e-5f;
        }
        check("transparent surfaces: the split (into the surface / off its interface) adds up to the whole, every model", ok);
        pbr::Surface s;
        s.albedo = glm::vec3(0.5f); s.roughness = 0.2f; s.model = pbr::kClearcoat; s.clearcoat = 1.0f; s.clearcoat_roughness = 0.05f;
        const glm::vec3 sky(1.3f, 1.5f, 2.0f), dark(0.1f);
        const glm::vec2 d2 = pbr::integrate_specular(0.6f, 0.2f);
        const glm::vec3 same = pbr::reflection_swap(s, V, sky, sky, sky, d2, 1.0f, 1.0f, 1.0f);
        const glm::vec3 darker = pbr::reflection_swap(s, V, dark, sky, sky, d2, 1.0f, 1.0f, 1.0f);
        const glm::vec3 no_ibl = pbr::reflection_swap(s, V, dark, sky, sky, d2, 1.0f, 0.0f, 1.0f);
        check("reflections: a ray that sees what the image light already gave adds nothing; a darker object reflected "
              "takes the sky's place (negative); with no image light the reflection is added whole",
              glm::length(same) < 1e-6f && darker.g < 0.0f && no_ibl.g > 0.0f && pbr::reflection_roughness(s) == 0.05f);
    }

    // ---- the G-buffer's surface target ----
    {
        bool ok = true;
        pbr::Surface s;
        pbr::unpack_surface(pbr::pack_surface(pbr::kStandard, 0.5f, 0, 0, glm::vec3(0), 0), s);
        ok = ok && s.model == pbr::kStandard && std::abs(s.reflectance - 0.5f) < 1.0f / 63.0f;
        pbr::unpack_surface(pbr::pack_surface(pbr::kClearcoat, 0.25f, 0.8f, 0.1f, glm::vec3(0), 0), s);
        ok = ok && s.model == pbr::kClearcoat && std::abs(s.reflectance - 0.25f) < 1.0f / 63.0f &&
             std::abs(s.clearcoat - 0.8f) < 1.0f / 255.0f && std::abs(s.clearcoat_roughness - 0.1f) < 1.0f / 255.0f;
        pbr::unpack_surface(pbr::pack_surface(pbr::kSheen, 0.9f, 0, 0, glm::vec3(0.2f, 0.4f, 0.6f), 0.7f), s);
        ok = ok && s.model == pbr::kSheen && std::abs(s.reflectance - 0.5f) < 1e-6f &&
             std::abs(s.sheen_roughness - 0.7f) < 1.0f / 63.0f && glm::length(s.sheen_color - glm::vec3(0.2f, 0.4f, 0.6f)) < 0.01f;
        // The clear value (all zero) reads as a standard surface of reflectance 0: nothing writes it
        // (every G-buffer shader writes the target), but it must not read as a layer.
        pbr::unpack_surface({0, 0, 0, 0}, s);
        ok = ok && s.model == pbr::kStandard;
        check("G-buffer surface target: standard, clearcoat and sheen pack and unpack (reflectance in 6 bits)", ok);
    }

    // ---- light through the surface (0.9.3) ----
    {
        // The IOR a reflectance stands for: glass's 1.5 is 0.5, water's 1.33 about 0.35.
        const float glass = pbr::ior_of(0.5f), water = pbr::ior_of(0.35f);
        check("transmission: reflectance 0.5 is IOR " + std::to_string(glass).substr(0, 5) + ", 0.35 is " +
                  std::to_string(water).substr(0, 5) + " (water ~1.33); F0 from that IOR is the reflectance's",
              std::abs(glass - 1.5f) < 1e-3f && std::abs(water - 1.33f) < 0.02f &&
                  std::abs(((glass - 1.0f) / (glass + 1.0f)) * ((glass - 1.0f) / (glass + 1.0f)) - 0.04f) < 1e-4f);
        // The exact Fresnel at normal incidence is F0; it rises toward 1 at grazing; past the critical angle
        // inside glass (sin > 1/1.5) nothing gets out.
        const float n0 = pbr::F_dielectric(1.0f, 1.0f / 1.5f), g = pbr::F_dielectric(0.02f, 1.0f / 1.5f);
        const float tir = pbr::F_dielectric(std::cos(0.8f), 1.5f), below = pbr::F_dielectric(std::cos(0.6f), 1.5f);
        check("transmission: the exact Fresnel is F0 face on (" + std::to_string(n0).substr(0, 5) + "), ~1 grazing, and total "
                  "internal reflection past the critical angle (inside at 0.8 rad: " + std::to_string(tir).substr(0, 4) +
                  "; 0.6 rad: " + std::to_string(below).substr(0, 4) + ")",
              std::abs(n0 - 0.04f) < 1e-3f && g > 0.85f && tir == 1.0f && below < 0.2f);
        // Snell's law: the ray into glass bends toward the normal, sin(in) = 1.5 sin(out).
        const glm::vec3 N(0, 0, 1), V = glm::normalize(glm::vec3(0.6f, 0.0f, 0.8f));
        const glm::vec3 t = glm::normalize(pbr::transmission_ray(N, V, 1.5f, 2.0f));
        const float sin_in = std::sqrt(1.0f - V.z * V.z), sin_out = std::sqrt(1.0f - t.z * t.z);
        check("transmission: the refracted ray obeys Snell's law (sin in / sin out = " +
                  std::to_string(sin_in / sin_out).substr(0, 5) + ") and goes into the surface; thin-walled is length 0",
              std::abs(sin_in / sin_out - 1.5f) < 1e-3f && t.z < 0.0f && t.x < 0.0f &&
                  glm::length(pbr::transmission_ray(N, V, 1.5f, 0.0f)) < 1e-6f &&
                  std::abs(glm::length(pbr::transmission_ray(N, V, 1.5f, 2.0f)) - 2.0f) < 1e-4f);
        // Beer-Lambert: white becomes the colour at the distance, its square at twice it, nothing without one.
        const glm::vec3 c(0.2f, 0.8f, 0.5f);
        const glm::vec3 at = pbr::volume_transmittance(c, 0.5f, 0.5f), twice = pbr::volume_transmittance(c, 0.5f, 1.0f);
        check("transmission: absorption turns white light the attenuation colour at its distance, squared at twice it, "
              "and none without a distance",
              glm::length(at - c) < 1e-4f && glm::length(twice - c * c) < 1e-4f &&
                  glm::length(pbr::volume_transmittance(c, 0.0f, 5.0f) - glm::vec3(1.0f)) < 1e-6f);
        // Dispersion: red bends least, blue most, around the IOR; none without it.
        const glm::vec3 d = pbr::dispersion_iors(1.5f, 1.0f), z = pbr::dispersion_iors(1.5f, 0.0f);
        check("transmission: dispersion splits the IOR per colour (red least, blue most) around it; none at 0",
              d.r < d.g && d.g < d.b && std::abs(d.g - 1.5f) < 1e-6f && z.r == z.b);
        // Energy: clear white glass in a uniform white world -- what its interface reflects plus what it lets
        // through is the light that arrives, face on or grazing, smooth or rough; tinted glass less; metal none.
        bool ok = true;
        float worst = 0.0f;
        for (float r : {0.05f, 0.4f})
            for (float nv : {0.2f, 0.6f, 1.0f}) {
                pbr::Surface s; s.albedo = glm::vec3(1.0f); s.roughness = r; s.reflectance = 0.5f;
                const glm::vec2 dfg = pbr::integrate_specular(nv, r);
                const glm::vec3 F0 = pbr::f0(s);
                const glm::vec3 reflected = F0 * dfg.x + glm::vec3(pbr::f90(F0) * dfg.y);
                const float e = (reflected + pbr::transmission_weight(s, dfg)).g;
                worst = std::max(worst, std::abs(e - 1.0f));
                ok = ok && e <= 1.001f && e > 0.98f;
            }
        pbr::Surface tinted; tinted.albedo = glm::vec3(0.9f, 0.2f, 0.1f); tinted.roughness = 0.1f;
        pbr::Surface metal = tinted; metal.metallic = 1.0f;
        const glm::vec2 dfg = pbr::integrate_specular(0.8f, 0.1f);
        check("transmission: clear glass reflects + lets through all the light that arrives (off by at most " +
                  std::to_string(worst).substr(0, 6) + "); tinted glass lets its colour through; a metal nothing",
              ok && pbr::transmission_weight(tinted, dfg).r > 4.0f * pbr::transmission_weight(tinted, dfg).b &&
                  glm::length(pbr::transmission_weight(metal, dfg)) < 1e-6f);
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
