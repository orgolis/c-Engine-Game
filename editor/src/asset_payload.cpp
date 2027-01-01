#include "asset_browser_panel.h"
#include "editor_windows.h"

#include <imgui.h>

#include <string>

// Accept ANY asset payload and hand back the path it carries.
//
// The browser tags a drag by the file's kind so a typed slot can refuse the
// wrong thing, but a general drop target wants all of them -- the decision
// about what a file MEANS is made from its extension, not from which payload
// tag it arrived under. That matters for one case in particular: an .hdr is
// dragged as a TEXTURE_ASSET, and treating it as a plain texture would set an
// object's albedo to an equirectangular sky.
std::string accept_any_asset_payload() {
    using AB = schizo::editor::AssetBrowserPanel;
    static const char* const kAll[] = {
        AB::kPayloadMesh, AB::kPayloadTexture, AB::kPayloadAudio, AB::kPayloadScript,
        AB::kPayloadScene, AB::kPayloadMaterial, AB::kPayloadPrefab, AB::kPayloadOther,
    };
    for (const char* tag : kAll) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(tag)) {
            const char* p = static_cast<const char*>(pl->Data);
            if (p && p[0]) return p;
        }
    }
    return {};
}
