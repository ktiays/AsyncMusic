//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Engine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "Settings.h"
#include "Text.h"

namespace asyncmusic::windows {

namespace {

/// What a file is called in the share: its name without folder or extension.
std::string displayName(const std::wstring& path) {
    std::wstring name = path;
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name.erase(0, slash + 1);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.erase(dot);
    return toUTF8(name);
}

/// The model the firmware reports (e.g. "Surface Laptop 5" or "XPS 13 9340"), if it is a real
/// one; announcements carry it as ASCII.
std::string firmwareModel() {
    wchar_t buffer[128] = {};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName", RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) {
        return {};
    }
    std::string model;
    for (const wchar_t* c = buffer; *c != 0; ++c) {
        if (*c >= 0x20 && *c < 0x7F) model.push_back(static_cast<char>(*c));
    }
    while (!model.empty() && model.back() == ' ') model.pop_back();
    // Placeholders boards ship with.
    for (const char* placeholder : {"To be filled by O.E.M.", "System Product Name", "Default string", "Not Applicable"}) {
        if (_stricmp(model.c_str(), placeholder) == 0) return {};
    }
    return model;
}

}  // namespace

ShareCenter::Device Engine::thisDevice() {
    ShareCenter::Device device;
    SYSTEM_POWER_STATUS power{};
    // 128: no system battery; 255: unknown.
    const bool hasBattery = GetSystemPowerStatus(&power) && power.BatteryFlag != 255 && (power.BatteryFlag & 128) == 0;
    device.kind = hasBattery ? ShareDeviceKind::laptop : ShareDeviceKind::desktop;
    device.model = firmwareModel();
    return device;
}

Engine::Engine(bool playsAudio) : playsAudio_(playsAudio) {
    session_ = std::make_unique<GroupSession>(settings::deviceIdentity(), settings::speakerSettings());
    output_ = std::make_unique<AudioOutput>(session_->renderer());
    output_->setManualOffset(settings::manualOffset());
    output_->setVolume(static_cast<float>(settings::volume()));
    session_->onSpeakerSettingsChange = [](const GroupSession::SpeakerSettings& speakers) { settings::setSpeakerSettings(speakers); };
    session_->onChange = [this] { changed(); };

    ShareCenter::Hooks hooks;
    hooks.setRole = [this](GroupSession::Role role) { applyRole(role); };
    hooks.isLoadingSource = [this] { return isLoadingTrack(); };
    hooks.sourceError = [this] { return loadError(); };
    shares_ = std::make_unique<ShareCenter>(*session_, thisDevice(), std::move(hooks));
    shares_->onChange = [this] { changed(); };
    alertsEnabled_ = settings::alertsEnabled();
    shares_->setAlertsEnabled(alertsEnabled_);
    shares_->start();
}

Engine::~Engine() {
    // The share center goes first: its thread calls into the session, the output and this
    // object. Then the session, whose threads call back into this object.
    shares_.reset();
    loading_.shutdown();
    output_->stop();
    session_.reset();
    stayAwake(false);
    if (powerRequest_ != nullptr) CloseHandle(powerRequest_);
}

void Engine::setOnChange(std::function<void()> action) {
    std::lock_guard<std::mutex> lock(onChangeMutex_);
    onChange_ = std::move(action);
}

void Engine::changed() {
    std::function<void()> action;
    {
        std::lock_guard<std::mutex> lock(onChangeMutex_);
        action = onChange_;
    }
    if (action) action();
}

void Engine::applyRole(GroupSession::Role role) {
    session_->setRole(role);
    stayAwake(role != GroupSession::Role::off);
    if (role == GroupSession::Role::off || !playsAudio_) {
        output_->stop();
    } else {
        output_->start();
    }
    changed();
}

void Engine::stayAwake(bool awake) {
    if (powerRequest_ == nullptr) {
        if (!awake) return;
        REASON_CONTEXT reason{};
        reason.Version = POWER_REQUEST_CONTEXT_VERSION;
        reason.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
        reason.Reason.SimpleReasonString = const_cast<LPWSTR>(L"Playing music in sync with other devices");
        powerRequest_ = PowerCreateRequest(&reason);
        if (powerRequest_ == INVALID_HANDLE_VALUE) powerRequest_ = nullptr;
    }
    if (powerRequest_ == nullptr) return;
    if (awake) {
        PowerSetRequest(powerRequest_, PowerRequestSystemRequired);
    } else {
        PowerClearRequest(powerRequest_, PowerRequestSystemRequired);
    }
}

void Engine::shareFile(const std::wstring& path) {
    if (shares_->state().isSharing) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sharedFile_ = path;
        loadError_.clear();
    }
    settings::addRecentFile(path);
    ++loadingTracks_;
    shares_->selectSource({displayName(path), ShareSourceKind::file});
    changed();
    loading_.async([this, path] {
        std::string error;
        auto file = loadMediaFile(path, error);
        bool current = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // A file chosen since supersedes this one.
            current = sharedFile_ == path;
            if (current) loadError_ = file ? std::string() : (error.empty() ? std::string("The file could not be read.") : error);
        }
        if (file && current) session_->addTrack(std::move(file));
        --loadingTracks_;
        changed();
    });
}

std::optional<std::wstring> Engine::sharedFile() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sharedFile_;
}

std::string Engine::loadError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loadError_;
}

void Engine::setManualOffset(double milliseconds) {
    output_->setManualOffset(milliseconds);
    settings::setManualOffset(milliseconds);
}

void Engine::setVolume(double volume) {
    output_->setVolume(static_cast<float>(volume));
    settings::setVolume(volume);
    changed();
}

void Engine::setAlertsEnabled(bool enabled) {
    alertsEnabled_ = enabled;
    settings::setAlertsEnabled(enabled);
    shares_->setAlertsEnabled(enabled);
}

void Engine::rename(const std::string& name) {
    settings::setDeviceName(name);
    session_->setIdentity(settings::deviceIdentity());
}

}  // namespace asyncmusic::windows
