// Reads files out of the game's resource.s4hd index and _resources folder
#pragma once
#include <stdint.h>
#include <vector>

bool VfsOpen(const char* gameDir);
bool VfsRead(const char* path, std::vector<uint8_t>& out);

// Changes whenever the file's contents change, 0 when the file is not in the index
uint64_t VfsStamp(const char* path);
