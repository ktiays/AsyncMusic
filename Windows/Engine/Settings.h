//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#pragma once

#include <asyncmusic/clock_sync.hpp>
#include <asyncmusic/session.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace asyncmusic::windows {

/// Per-user settings, kept in the registry under `HKCU\Software\AsyncMusic`.
namespace settings {

/// This device's stable ID (created on first use) and the name others see: the one set with
/// `setDeviceName`, or the computer's name.
DeviceIdentity deviceIdentity();
/// The name set by the user, if any.
std::optional<std::string> customDeviceName();
/// Pass an empty name to go back to the computer's name.
void setDeviceName(const std::string& name);

double manualOffset();
void setManualOffset(double milliseconds);

/// The volume shares play at, from 0 to 1.
double volume();
void setVolume(double volume);

/// "Show Alert" (true) or "Only List": whether a share starting nearby raises an alert.
bool alertsEnabled();
void setAlertsEnabled(bool enabled);

/// Audio files shared lately, most recent first.
std::vector<std::wstring> recentFiles();
/// Puts `path` first in the recent files.
void addRecentFile(const std::wstring& path);

/// The leader's speaker layout and channel assignments.
GroupSession::SpeakerSettings speakerSettings();
void setSpeakerSettings(const GroupSession::SpeakerSettings& settings);

}  // namespace settings

}  // namespace asyncmusic::windows
