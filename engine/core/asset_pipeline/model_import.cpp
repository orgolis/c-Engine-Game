// One call for the model files the editor, the physics and the cooker read.

#include "model_import.h"

#include "fbx_import.h"
#include "obj_import.h"
#include "usd_import.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <string>

namespace schizo::assets {

namespace {

std::string ending_of(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    std::string e = dot == std::string::npos ? std::string() : path.substr(dot);
    std::transform(e.begin(), e.end(), e.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e;
}

bool is_usd(const std::string& e) {
    return e == ".usd" || e == ".usda" || e == ".usdc" || e == ".usdz";
}

}  // namespace

bool can_import_model(const std::string& path) {
    const std::string e = ending_of(path);
    return e == ".obj" || e == ".fbx" || is_usd(e);
}

bool import_model(const std::string& path, ImportedScene& out, std::string* why) {
    std::string reason;
    bool ok = false;
    try {
        const std::string e = ending_of(path);
        if (e == ".obj") {
            ok = import_obj(path, out);
            if (!ok) reason = "it cannot be opened, or has no faces in it";
        } else if (e == ".fbx") {
            ok = import_fbx(path, out, &reason);
        } else if (is_usd(e)) {
            ok = import_usd(path, out, &reason);
        } else {
            reason = "'" + e + "' is not a model file this engine reads";
        }
    } catch (const std::exception& e) {
        ok = false;
        reason = e.what();
    } catch (...) {
        ok = false;
        reason = "the importer gave up";
    }
    if (!ok) out = ImportedScene{};
    while (!reason.empty() && std::isspace(static_cast<unsigned char>(reason.back()))) reason.pop_back();
    if (why) *why = std::move(reason);
    return ok;
}

}  // namespace schizo::assets
