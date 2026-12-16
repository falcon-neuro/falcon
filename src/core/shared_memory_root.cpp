#pragma once
#include <string_view>

// Where a run shares memory with the UI, by both of which this is included: in memory only, never
// on disk, and emptied at every boot. /dev/shm/falcon/<pipeline's folder>/<run's directory>/ holds
// a block for each processor that shares one, named after it.
inline constexpr std::string_view SHARED_MEMORY_ROOT = "/dev/shm/falcon";
