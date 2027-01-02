#pragma once
/**
 * @file project_check_panel.h
 * @brief The window "Check Project": names that lead nowhere, and files nothing uses any more.
 */

struct EditorState;

/// Once a frame; draws nothing while it is shut (EditorState::show_project_check).
void ShowProjectCheck(EditorState& st);
