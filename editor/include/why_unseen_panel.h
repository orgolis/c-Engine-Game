#pragma once
/**
 * @file why_unseen_panel.h
 * @brief The window "Why can I not see this?": the reasons for the selected object, a button for each.
 */

struct EditorState;

/// Once a frame; draws nothing while it is shut (EditorState::show_why_unseen).
void ShowWhyUnseen(EditorState& st);
