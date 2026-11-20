//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#pragma once

#include <asyncmusic/session.hpp>
#include <asyncmusic/share_center.hpp>

#include <asyncmusic/serial_queue.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "AudioOutput.h"
#include "MediaLoader.h"

namespace asyncmusic::windows {

/// Everything the Windows app runs: the group session, the audio output playing it, and the
/// share center (listening for shares nearby and joining one, or sharing an audio file), wired
/// together and kept in step with the role.
class Engine {
public:
    /// `playsAudio`: whether joining or sharing starts the audio output (the command line tool
    /// can follow without it).
    explicit Engine(bool playsAudio = true);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /// `action` is called from background threads whenever the session or the share center
    /// changed.
    void setOnChange(std::function<void()> action);

    GroupSession& session() { return *session_; }
    ShareCenter& shares() { return *shares_; }
    const AudioOutput& output() const { return *output_; }

    /// Loads an audio file in the background and selects it as what to share (not while
    /// sharing).
    void shareFile(const std::wstring& path);
    /// The file selected to share, if any.
    std::optional<std::wstring> sharedFile() const;
    bool isLoadingTrack() const { return loadingTracks_.load() > 0; }
    /// Why the last file could not be loaded (empty if it could).
    std::string loadError() const;

    double manualOffset() const { return output_->manualOffset(); }
    void setManualOffset(double milliseconds);

    /// The volume shares play at, from 0 to 1; remembered.
    double volume() const { return output_->volume(); }
    void setVolume(double volume);

    /// "Show Alert" or "Only List"; remembered.
    bool alertsEnabled() const { return alertsEnabled_.load(); }
    void setAlertsEnabled(bool enabled);

    /// Pass an empty name to go back to the computer's name.
    void rename(const std::string& name);

    /// What this PC tells listeners about itself: a laptop if it has a system battery, and the
    /// model its firmware reports.
    static ShareCenter::Device thisDevice();

private:
    /// The share center's `setRole` hook: audio runs, and the computer stays awake, only while
    /// part of a group.
    void applyRole(GroupSession::Role role);
    /// Keeps the computer from sleeping while it is part of a group: the clock sync and the
    /// music would stop, and the group lose this device.
    void stayAwake(bool awake);
    void changed();

    const bool playsAudio_;
    MediaFoundationScope mediaFoundation_;
    std::unique_ptr<GroupSession> session_;
    std::unique_ptr<AudioOutput> output_;
    std::unique_ptr<ShareCenter> shares_;
    void* powerRequest_ = nullptr;
    std::atomic<bool> alertsEnabled_{true};
    /// Loading files can take a while; it may hold up neither the session's thread nor the UI.
    SerialQueue loading_{"asyncmusic.loading"};
    std::atomic<int> loadingTracks_{0};
    mutable std::mutex mutex_;
    std::string loadError_;
    std::optional<std::wstring> sharedFile_;
    std::mutex onChangeMutex_;
    std::function<void()> onChange_;
};

}  // namespace asyncmusic::windows
