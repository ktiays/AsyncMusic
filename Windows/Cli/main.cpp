//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

// Runs the Windows engine without UI, for testing over ssh:
//
//     asyncmusic-cli listen [--seconds N] [--join <share name> | --join-first] [--channel left|right] [--only-list] [--no-audio]
//     asyncmusic-cli join <share name | ip:port> [--seconds N] [--channel left|right] [--offset ms] [--no-audio]
//     asyncmusic-cli share <audio file> [--seconds N] [--stereo]
//
// Listening needs inbound UDP on the share discovery port (41750) and sharing needs inbound UDP
// and TCP on ports the system picks, so other devices only reach a command line tool that the
// firewall lets through.

#include <windows.h>

#include <asyncmusic/session.hpp>
#include <asyncmusic/share_center.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

#include "AudioOutput.h"
#include "Engine.h"
#include "Settings.h"
#include "Text.h"

using namespace asyncmusic;
using namespace asyncmusic::windows;

namespace {

void sleepSeconds(double seconds) {
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
}

const char* syncTitle(ShareCenter::SyncStatus status) {
    switch (status) {
    case ShareCenter::SyncStatus::connecting: return "connecting";
    case ShareCenter::SyncStatus::syncing: return "in sync";
    case ShareCenter::SyncStatus::reconnecting: return "reconnecting";
    case ShareCenter::SyncStatus::failed: return "failed";
    }
    return "?";
}

const char* channelTitle(SpeakerChannel channel) {
    switch (channel) {
    case SpeakerChannel::full: return "Both Channels";
    case SpeakerChannel::left: return "Left";
    case SpeakerChannel::right: return "Right";
    }
    return "?";
}

/// Prints the session log lines not printed yet (the log keeps the most recent 200).
void printLog(const GroupSession::Snapshot& state, size_t& printed) {
    if (state.log.size() < printed) printed = 0;
    for (size_t i = printed; i < state.log.size(); ++i) std::printf("  | %s\n", state.log[i].text.c_str());
    printed = state.log.size();
}

/// Prints the shares heard and the alerts whenever they change.
void printShares(const ShareCenter::State& state, std::string& printed) {
    std::string text;
    for (const auto& share : state.nearby) {
        text += "  share " + std::to_string(share.id) + ": " + share.info.name + " - " + share.summary() + " @ " + share.address.toString()
            + (state.joined && state.joined->id == share.id ? " (joined)" : "") + "\n";
    }
    for (const auto& alert : state.alerts) text += "  ALERT: " + alert.info.name + " is sharing " + alert.summary() + "\n";
    if (!state.discoveryError.empty()) text += "  discovery: " + state.discoveryError + "\n";
    if (text == printed) return;
    printed = text;
    std::printf("%s", text.empty() ? "  (no shares nearby)\n" : text.c_str());
}

void printPlayback(Engine& engine, const ShareCenter::State& shares) {
    const GroupSession::Snapshot state = engine.session().snapshot();
    const RenderStats stats = engine.session().renderer().latestStats();
    const AudioOutput::Status device = engine.output().status();
    std::printf("%s | %s | %s | err %+.0fus corr %+.0fppm jumps %d | media %.2fs buffered %.2fs gaps %d peak %.2f | %s %.0fHz%s\n",
        shares.joined ? ("joined " + shares.joined->info.name).c_str() : "not joined", syncTitle(shares.syncStatus), channelTitle(shares.channel),
        stats.errorMicroseconds, stats.correctionPPM, stats.jumps, stats.mediaSeconds, stats.bufferedSeconds, stats.gaps, stats.outputPeak,
        device.deviceName.c_str(), device.sampleRate, device.error.empty() ? "" : (" ERROR " + device.error).c_str());
}

bool timeLeft(std::chrono::steady_clock::time_point start, double seconds) {
    return seconds <= 0 || std::chrono::steady_clock::now() - start < std::chrono::duration<double>(seconds);
}

/// Listens for shares, printing them and their alerts; joins one by name, or the first heard.
int listen(double seconds, const std::string& joinName, bool joinFirst, bool alerts, bool audio, double offset, std::optional<SpeakerChannel> side) {
    Engine engine(audio);
    // An explicit --offset is remembered, like the app's slider.
    if (offset != engine.manualOffset()) engine.setManualOffset(offset);
    ShareCenter& center = engine.shares();
    center.setAlertsEnabled(alerts);
    center.refresh();
    std::string printedShares;
    size_t printedLog = 0;
    bool joined = false;
    const auto start = std::chrono::steady_clock::now();
    while (timeLeft(start, seconds)) {
        sleepSeconds(1);
        const ShareCenter::State state = center.state();
        printShares(state, printedShares);
        if (!joined && !state.joined) {
            for (const auto& share : state.nearby) {
                if (joinFirst || (!joinName.empty() && share.info.name == joinName)) {
                    std::printf("Joining %s\n", share.info.name.c_str());
                    center.join(share.id);
                    joined = true;
                    break;
                }
            }
        }
        if (state.joined) {
            // In a stereo pair, ask for a side once.
            if (side && state.joinedLayout == SpeakerLayout::stereoPair && state.channel != *side) {
                std::printf("Asking for the %s channel\n", channelTitle(*side));
                center.requestChannel(*side);
                side.reset();
            }
            printLog(engine.session().snapshot(), printedLog);
            printPlayback(engine, state);
        }
        std::fflush(stdout);
    }
    return 0;
}

/// Joins a share by name (waiting for it to be heard) or follows a leader at an address.
int join(const std::string& target, double seconds, double offset, bool audio, std::optional<SpeakerChannel> side) {
    const auto colon = target.rfind(':');
    std::optional<net::Address> address;
    if (colon != std::string::npos) {
        address = net::Address::fromString(target.substr(0, colon), static_cast<uint16_t>(std::stoi(target.substr(colon + 1))));
    }
    if (!address) return listen(seconds, target, false, false, audio, offset, side);

    Engine engine(audio);
    if (offset != engine.manualOffset()) engine.setManualOffset(offset);
    engine.shares().joinAddress(target, *address);
    if (side) engine.shares().requestChannel(*side);
    size_t printedLog = 0;
    const auto start = std::chrono::steady_clock::now();
    while (timeLeft(start, seconds)) {
        sleepSeconds(1);
        printLog(engine.session().snapshot(), printedLog);
        printPlayback(engine, engine.shares().state());
        std::fflush(stdout);
    }
    return 0;
}

/// Shares an audio file: leads, plays it on every device that joins, and announces the share.
int share(const std::wstring& file, double seconds, bool stereo) {
    Engine engine;
    ShareCenter& center = engine.shares();
    center.setMode(ShareCenter::Mode::share);
    center.setLayout(stereo ? SpeakerLayout::stereoPair : SpeakerLayout::everywhere);
    engine.shareFile(file);
    center.startSharing();
    size_t printedLog = 0;
    const auto start = std::chrono::steady_clock::now();
    while (timeLeft(start, seconds)) {
        sleepSeconds(1);
        const ShareCenter::State state = center.state();
        const GroupSession::Snapshot session = engine.session().snapshot();
        printLog(session, printedLog);
        std::string listeners;
        for (const auto& listener : state.listeners) {
            listeners += listener.name + (listener.channel ? std::string(" [") + channelTitle(*listener.channel) + "]" : "") + "; ";
        }
        const RenderStats stats = engine.session().renderer().latestStats();
        std::printf("%s | port %u | %s | media %.2fs peak %.2f | Listening · %zu: %s\n", state.isSharing ? "sharing" : "not sharing", session.leaderPort,
            state.shareProblem.empty() ? "playing" : state.shareProblem.c_str(), stats.mediaSeconds, stats.outputPeak, state.listeners.size(),
            listeners.empty() ? "none" : listeners.c_str());
        std::fflush(stdout);
    }
    center.stopSharing();
    // Lets the goodbyes go out.
    sleepSeconds(1);
    return 0;
}

void usage() {
    std::printf("usage:\n"
                "  asyncmusic-cli listen [--seconds N] [--join <share name> | --join-first] [--channel left|right] [--only-list] [--no-audio]\n"
                "  asyncmusic-cli join <share name | ip:port> [--seconds N] [--channel left|right] [--offset ms] [--no-audio]\n"
                "  asyncmusic-cli share <audio file> [--seconds N] [--stereo]\n");
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IOFBF, 1 << 16);
    if (argc < 2) {
        usage();
        return 2;
    }
    const std::string command = argv[1];
    double seconds = 0;
    double offset = settings::manualOffset();
    bool audio = true;
    bool alerts = true;
    bool joinFirst = false;
    bool stereo = false;
    std::string joinName;
    std::string positional;
    std::optional<SpeakerChannel> side;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) seconds = std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--offset") == 0 && i + 1 < argc) offset = std::atof(argv[++i]);
        else if (std::strcmp(argv[i], "--join") == 0 && i + 1 < argc) joinName = argv[++i];
        else if (std::strcmp(argv[i], "--join-first") == 0) joinFirst = true;
        else if (std::strcmp(argv[i], "--only-list") == 0) alerts = false;
        else if (std::strcmp(argv[i], "--no-audio") == 0) audio = false;
        else if (std::strcmp(argv[i], "--stereo") == 0) stereo = true;
        else if (std::strcmp(argv[i], "--channel") == 0 && i + 1 < argc) {
            const std::string value = argv[++i];
            side = value == "right" || value == "R" ? SpeakerChannel::right : SpeakerChannel::left;
        }
        else positional = argv[i];
    }
    if (command == "listen") return listen(seconds, joinName, joinFirst, alerts, audio, offset, side);
    if (command == "join" && !positional.empty()) return join(positional, seconds, offset, audio, side);
    if (command == "share" && !positional.empty()) return share(toUTF16(positional), seconds, stereo);
    usage();
    return 2;
}
