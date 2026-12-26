#pragma once

/// `headless <project> --scenario <file or name>` or `--scenarios`: plays scenarios
/// that expect something, without a window. Its exit code: 0 all of them passed,
/// 1 one failed, 2 it could not begin.
bool asks_for_scenarios(int argc, char** argv);
int  play_scenarios(int argc, char** argv);
