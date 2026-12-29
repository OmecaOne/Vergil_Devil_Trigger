#pragma once

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

// CLibUtilsQTR 2.5.1's DynamicFormTracker.hpp uses this without including it.
#include <unordered_set>

namespace logger = SKSE::log;
using namespace std::literals;

// The runtimes this DLL was built for (CMakeLists.txt, PLUGIN_RUNTIME), logged at load.
#ifndef PLUGIN_RUNTIME_NAME
#	define PLUGIN_RUNTIME_NAME "unknown"
#endif
