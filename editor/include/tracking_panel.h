#pragma once

#include <string>

namespace schizo::editor {

/// The tracking tool's window (phase T5): the recorder's last frames, or a
/// capture read from disk, as a timeline of every thread and the GPU; each
/// zone's cost a frame; memory and command counters over time; the issues
/// found (spikes and what ran in them, warnings, memory that only grows, the
/// GPU budget); and two captures compared zone by zone. `captures_dir` is
/// where captures are saved and listed.
void ShowTrackingWindow(bool* open, const std::string& captures_dir);

/// What the graphics memory is for now, as a table (profiler/gpumem.h).
void ShowGpuMemoryKinds();

}  // namespace schizo::editor
