#pragma once

// ============================================================================
// A project is opened and closed here, whoever asks for it: the Hub (--project), the
// launcher, a game window.
//
// When an editor went down with it, there is a question first (project_question.h), and
// nothing of the project is loaded before the answer: what was not saved can be opened
// again, and a project that brings the editor down can be opened without its scripts and
// its editor extensions.
// ============================================================================

#include "project.h"
#include "project_question.h"

#include <optional>
#include <string>

struct EditorState;                       // editor_state.h

struct HowToOpen {
    std::string scene = {};                        // this one, and not the one the project starts with
    bool        without_scripts = false;           // a safe start: no scripts in Play, no editor extensions
    bool        no_scene = false;                  // an empty one
    schizo::editor::LeftOver* copy = nullptr;      // with what is in it, as it was: not saved
};
void OpenProject(EditorState& st, const schizo::project::ProjectManifest& project, const HowToOpen& how = {});

/// One that is not opened yet: there is something to ask first.
struct WaitingProject {
    schizo::project::ProjectManifest project;
    std::string                      scene;
    schizo::editor::ProjectQuestion  question;
};
/// Before anything of the project is read. Nothing to ask: it can be opened, and from now on
/// a crash is one while it is opened.
std::optional<WaitingProject> AskFirst(const schizo::project::ProjectManifest& project, const std::string& scene, bool without_scripts);
/// Opens it, now or after the answer.
void OpenProjectOrAsk(EditorState& st, const schizo::project::ProjectManifest& project, bool without_scripts);
/// The question of EditorState::waiting_project, once a frame, and what follows from the answer.
void AskAboutProject(EditorState& st);

/// Back to the launcher. Asks about everything that is not saved.
void CloseProject(EditorState& st);

/// The end of a safe start: "Load Scripts and Extensions".
void LoadScriptsAndExtensions(EditorState& st);

/// Once a frame, when the interface is drawn: a copy of what is not saved, when it is time
/// for one (autosave.h).
void AutosaveFrame(EditorState& st);
/// The editor cannot go on. What is not saved goes into a copy, if there is none of it yet.
/// True when there is one: it is offered at the next start.
bool KeepWorkForNextStart(EditorState& st);
