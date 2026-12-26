#pragma once
// Text shown to the player instead of closing without a word.
#include <string>
namespace outrun::vita {
// Draws the text and waits for Cross. Needs free CDRAM: only before vitaGL starts.
void show_message(const std::string& text);
// What the player still has to install, or an empty string.
std::string missing_requirement();
// The game stopped with an error while vitaGL held the memory of the screen:
// leave the text in a file and start again, to show it from a clean process.
void restart_with_error(const std::string& text);
std::string take_pending_error();
}
