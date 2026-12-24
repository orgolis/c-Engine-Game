#!/usr/bin/env bash
set -euo pipefail

# Export one GameWorldshaper project as one self-extracting Linux file.
# Usage: tools/export_game_linux.sh /path/to/project.schizo [output-directory]

if [[ $# -lt 1 || $# -gt 2 ]]; then
    echo "Usage: $0 /path/to/project.schizo [output-directory]" >&2
    exit 2
fi

gws_script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
gws_repo_root="$(cd -- "$gws_script_dir/.." && pwd)"
gws_manifest="$(realpath -- "$1")"
gws_project_dir="$(dirname -- "$gws_manifest")"

if [[ ! -f "$gws_manifest" ]]; then
    echo "Project manifest not found: $gws_manifest" >&2
    exit 2
fi

gws_project_name="$(awk -F= '
    /^[[:space:]]*name[[:space:]]*=/ {
        value=$0; sub(/^[^=]*=[[:space:]]*/, "", value); print value; exit
    }' "$gws_manifest")"
gws_default_scene="$(awk -F= '
    /^[[:space:]]*default_scene[[:space:]]*=/ {
        value=$0; sub(/^[^=]*=[[:space:]]*/, "", value); print value; exit
    }' "$gws_manifest")"

if [[ -z "$gws_project_name" || -z "$gws_default_scene" ]]; then
    echo "project.schizo must contain name and default_scene" >&2
    exit 2
fi
if [[ ! -f "$gws_project_dir/$gws_default_scene" ]]; then
    echo "Default scene not found: $gws_project_dir/$gws_default_scene" >&2
    echo "Save the scene in the editor before exporting." >&2
    exit 2
fi

gws_game_name="$(printf '%s' "$gws_project_name" | tr -cs 'A-Za-z0-9._-' '_')"
gws_output="${2:-$gws_project_dir/dist/linux}"
gws_output="$(realpath -m -- "$gws_output")"
gws_single_file="$(dirname -- "$gws_output")/${gws_game_name}-linux-x86_64.run"
if [[ -e "$gws_single_file" ]]; then
    echo "Single-file export already exists: $gws_single_file" >&2
    echo "Choose another output directory or remove the old export intentionally." >&2
    exit 2
fi

if [[ -f "$gws_repo_root/CMakeLists.txt" && -f "$gws_repo_root/CMakePresets.json" ]]; then
    echo "[1/5] Configuring the optimized Linux build"
    # CMake resolves CMakePresets.json from its working directory, not from
    # -S. The editor deliberately runs inside the open project directory, so
    # enter the engine repository before using its build preset.
    cd -- "$gws_repo_root"
    cmake --preset linux-release

    echo "[2/5] Building the runtime"
    # Leave CPU/GPU headroom for the editor that launched this background task.
    cmake --build --preset linux-release --target editor --parallel 4
    gws_runtime="$gws_repo_root/build/linux-release/bin/editor"
else
    # Hub-installed engines contain a ready release runtime instead of source.
    echo "[1/5] Using the installed Linux engine"
    echo "[2/5] Reusing its release runtime"
    gws_runtime="$gws_repo_root/editor"
fi
if [[ ! -x "$gws_runtime" ]]; then
    echo "Runtime build missing: $gws_runtime" >&2
    exit 1
fi

gws_stage="$(mktemp -d /tmp/gameworldshaper-export.XXXXXX)"
trap 'rm -rf -- "$gws_stage"' EXIT
mkdir -p "$gws_stage/bin" "$gws_stage/project" "$gws_stage/assets"

echo "[3/5] Copying the saved project and runtime content"
tar -C "$gws_project_dir" \
    --exclude='./dist' \
    --exclude='./cache' \
    --exclude='./diagnostics' \
    --exclude='./.autosave' \
    --exclude='./editor_scripts' \
    --exclude='./editor.ini' \
    --exclude='./editor_layout.version' \
    --exclude='./.git' \
    -cf - . | tar -C "$gws_stage/project" -xf -

install -m 755 "$gws_runtime" "$gws_stage/bin/worldshaper-runtime"
for gws_asset_group in skies scripts; do
    if [[ -d "$gws_repo_root/assets/$gws_asset_group" ]]; then
        cp -a "$gws_repo_root/assets/$gws_asset_group" "$gws_stage/assets/"
    fi
done

# The licences of the Engine and of everything it contains go with every game.
mkdir -p "$gws_stage/licenses"
install -m 644 "$gws_repo_root/LICENSE" "$gws_stage/licenses/GameWorldshaper-LICENSE.txt"
install -m 644 "$gws_repo_root/THIRD_PARTY_NOTICES.md" "$gws_stage/licenses/THIRD_PARTY_NOTICES.md"

# Script SDK files are defaults, not project content. Merge them without
# replacing a project file with the same name.
mkdir -p "$gws_stage/project/assets/scripts"
if [[ -d "$gws_repo_root/assets/scripts" ]]; then
    cp -an "$gws_repo_root/assets/scripts/." "$gws_stage/project/assets/scripts/"
fi

gws_shader_compiler="$gws_repo_root/build/linux-release/bin/glslangValidator"
if [[ ! -x "$gws_shader_compiler" ]]; then
    gws_shader_compiler="$gws_repo_root/glslangValidator"
fi
if [[ -x "$gws_shader_compiler" ]]; then
    install -m 755 "$gws_shader_compiler" "$gws_stage/bin/glslangValidator"
fi

echo "[4/5] Creating the game launcher"
printf '%s\n' \
    '#!/bin/sh' \
    'gws_game_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)' \
    'cd -- "$gws_game_dir"' \
    'exec "$gws_game_dir/bin/worldshaper-runtime" --game --project "$gws_game_dir/project/project.schizo" "$@"' \
    > "$gws_stage/$gws_game_name"
chmod 755 "$gws_stage/$gws_game_name"

printf '%s\n' \
    "$gws_project_name — Linux export" \
    "Start: ./$gws_game_name" \
    "Scene: $gws_default_scene" \
    "ESC releases input; click the game to resume. Close the window to quit." \
    "Licences: in the folder licenses, or $(basename -- "$gws_single_file") --licenses" \
    > "$gws_stage/README.txt"

echo "[5/5] Creating the self-extracting single-file game"
mkdir -p "$(dirname -- "$gws_single_file")"
# A .run is two files joined into one:
#   1. this small shell program, which Linux can execute directly;
#   2. the compressed game folder appended after __GWS_PAYLOAD__.
# At startup the shell finds that marker, extracts everything after it into a
# temporary folder, starts the real engine binary, then removes the folder.
# Nobody sees that folder, so `MyGame.run --licenses` prints the licences in it.
{
    printf '%s\n' \
        '#!/usr/bin/env bash' \
        'set -euo pipefail' \
        "gws_launcher=$(printf '%q' "$gws_game_name")" \
        'gws_payload_line="$(awk '\''/^__GWS_PAYLOAD__$/ { print NR + 1; exit }'\'' "$0")"' \
        'if [[ "${1:-}" == --licenses ]]; then' \
        '    tail -n +"$gws_payload_line" "$0" | tar -xzO ./licenses' \
        '    exit' \
        'fi' \
        'gws_temp_dir="$(mktemp -d /tmp/gameworldshaper-game.XXXXXX)"' \
        'gws_cleanup() { rm -rf -- "$gws_temp_dir"; }' \
        'trap gws_cleanup EXIT' \
        'tail -n +"$gws_payload_line" "$0" | tar -xz -C "$gws_temp_dir"' \
        'set +e' \
        '"$gws_temp_dir/$gws_launcher" "$@"' \
        'gws_exit_code=$?' \
        'set -e' \
        'exit "$gws_exit_code"' \
        '__GWS_PAYLOAD__'
    # This archive becomes the binary payload at the end of the .run file.
    tar -C "$gws_stage" -czf - .
} > "$gws_single_file"
chmod 755 "$gws_single_file"

echo
echo "Export complete: $gws_single_file"
