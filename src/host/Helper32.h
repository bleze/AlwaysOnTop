#pragma once

#include <string>

// Starts the 32-bit helper that adds our menu items to 32-bit apps, writing its
// files next to the exe first if they're missing. Returns false if that isn't
// possible, in which case only 64-bit apps are covered.
bool StartHelper32(const std::wstring& directory);

// Stops the helper and waits for it to release its hooks.
void StopHelper32();

// Whether a file in the app's directory belongs to the running version's helper.
[[nodiscard]] bool IsCurrentHelper32File(const wchar_t* fileName);
