#pragma once

// Full-screen two-pane file explorer (`files`). Both panes start in
// `start_dir` (absolute). When it closes, the shell's current directory
// becomes the folder of the pane that was active.
namespace files {
int run(const char* start_dir);
}
