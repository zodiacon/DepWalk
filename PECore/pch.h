#pragma once

#define WIN32_LEAN_AND_MEAN             // Exclude rarely-used stuff from Windows headers
#define NOMINMAX						// LIEF's headers use std::min and std::max

#include <Windows.h>
#include <string>
#include <vector>
#include <optional>
#include <memory>
#include <string_view>
