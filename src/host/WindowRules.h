#pragma once

#include <windows.h>

#include <string>

// Pins the apps the user wants always pinned, now and whenever they open a
// window. Call again when the list of those apps changes.
void ApplyAutoPin();
// Also pins the open windows of one app, including those unpinned by hand.
void PinAppWindows(const std::wstring& app);

// Outlines the windows we pinned, if that's turned on, and undoes our effects
// on those that no longer are. Returns false if there's nothing to keep an eye
// on.
bool SyncPinnedWindows();
void RefreshOutlineColor();

// Hides every window of the boss key's apps, or brings them back. Returns false
// if there was nothing to do.
bool ToggleBossKey();

// Undoes outlines and opacity on every window. For when we're quitting, but not
// when a new instance is taking over.
void RemoveWindowEffects();
void StopAutoPin();
