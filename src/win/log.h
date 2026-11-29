#pragma once
#include <string>

namespace vtc {

// Appends a line to %ProgramData%\VirtualTrainingCamera\logs\<module>.log (rotates at 1 MB).
// Never throws; silently does nothing if the folder is not writable.
void log_init(const char* module_name);
void log_line(const char* fmt, ...);

// %ProgramData%\VirtualTrainingCamera (no trailing slash).
std::wstring data_dir();

}  // namespace vtc
