//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#pragma once

#include "MainWindow.g.h"

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Engine.h"

namespace winrt::AsyncMusic::implementation {

/// The app's only window, laid out like the Mac app's: Listen | Share in the title bar; the share
/// joined and the others nearby; a file to share, then who listens to it; settings and
/// diagnostics. New shares nearby raise an alert, in the window while it is in front, as a
/// Windows notification otherwise. The engine runs on background threads; the window redraws
/// from its state on a short timer whenever something changed.
struct MainWindow : MainWindowT<MainWindow> {
    MainWindow();

    /// A click on one of the app's notifications (on a background thread). Joins from the
    /// notification's Join button work while the window is minimized.
    void handleNotification(Windows::Foundation::Collections::IMap<hstring, hstring> const& arguments);

    void OnBack(Microsoft::UI::Xaml::Controls::TitleBar const& sender, Windows::Foundation::IInspectable const& args);
    void OnModeChanged(Microsoft::UI::Xaml::Controls::SelectorBar const& sender, Microsoft::UI::Xaml::Controls::SelectorBarSelectionChangedEventArgs const& args);
    void OnShowSettings(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnShowDiagnostics(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnLeave(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnChannelChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    void OnVolumeChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const& args);
    void OnChooseFile(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnRecentSelected(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    void OnLayoutChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    void OnStartSharing(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnStopSharing(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnRename(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnNameKeyDown(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
    void OnAlertBehaviorChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& args);
    void OnOffsetChanged(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const& args);
    void OnCloseAlert(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnCopyReport(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);
    void OnClearLog(Windows::Foundation::IInspectable const& sender, Microsoft::UI::Xaml::RoutedEventArgs const& args);

private:
    using Mode = asyncmusic::ShareCenter::Mode;
    enum class Page { main, settings, diagnostics };

    /// Value cells of the diagnostics rows.
    struct Rows {
        Microsoft::UI::Xaml::Controls::TextBlock role{nullptr}, device{nullptr}, deviceID{nullptr}, status{nullptr}, mode{nullptr}, discovery{nullptr},
            nearby{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock followers{nullptr}, members{nullptr}, clockPort{nullptr}, announcing{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock connectedTo{nullptr}, offset{nullptr}, skew{nullptr}, leaderClock{nullptr}, fitJitter{nullptr},
            minimumRoundTrip{nullptr}, asymmetry{nullptr}, rounds{nullptr}, lastRound{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock layout{nullptr}, channel{nullptr}, now{nullptr}, position{nullptr}, scheduleError{nullptr},
            correction{nullptr}, repositions{nullptr}, gaps{nullptr}, level{nullptr}, buffered{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock outputDevice{nullptr}, outputState{nullptr}, sampleRate{nullptr}, buffer{nullptr},
            streamLatency{nullptr}, timestampJitter{nullptr}, volume{nullptr};
    };

    void setUpWindow();
    void setUpNotifications();
    void openFileFromCommandLine();
    void buildDiagnostics();
    void show(Page page);
    void requestMode(Mode mode);
    fire_and_forget confirmModeSwitch(Mode mode);
    void tick();
    void refresh(const asyncmusic::ShareCenter::State& shares, const asyncmusic::GroupSession::Snapshot& session);
    void refreshListen(const asyncmusic::ShareCenter::State& shares, const asyncmusic::GroupSession::Snapshot& session);
    void refreshNearby(const asyncmusic::ShareCenter::State& shares);
    void refreshShare(const asyncmusic::ShareCenter::State& shares);
    void refreshRecentFiles();
    void refreshLayoutPickers(asyncmusic::SpeakerLayout layout);
    void refreshListeners(const asyncmusic::ShareCenter::State& shares);
    void refreshAlerts(const asyncmusic::ShareCenter::State& shares);
    void showAlertCard(const std::vector<asyncmusic::ShareCenter::Share>& alerts);
    void showNotifications(const std::vector<asyncmusic::ShareCenter::Share>& alerts);
    void removeNotifications(const std::set<uint64_t>& keep);
    bool isInFront();
    bool isMinimized();
    void restore();
    std::optional<std::wstring> pickAudioFile();
    void refreshDiagnostics(const asyncmusic::ShareCenter::State& shares, const asyncmusic::GroupSession::Snapshot& state);
    void refreshLive(const asyncmusic::GroupSession::Snapshot& state);
    void drawCharts(const asyncmusic::GroupSession::Snapshot& state);
    std::string report() const;

    std::unique_ptr<asyncmusic::windows::Engine> engine_;
    Microsoft::UI::Dispatching::DispatcherQueue dispatcher_{nullptr};
    Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    /// Closes the alert after a while: unanswered, its shares are only listed.
    Microsoft::UI::Dispatching::DispatcherQueueTimer alertTimer_{nullptr};
    std::atomic<bool> dirty_{true};
    uint64_t drawnShareRevision_ = 0;
    Page page_ = Page::main;
    /// A mode asked for that the share center hasn't applied yet.
    std::optional<Mode> pendingMode_;
    bool isConfirmingMode_ = false;
    bool isUpdatingMode_ = false;
    bool isUpdatingVolume_ = false;
    bool isUpdatingLayout_ = false;
    bool isUpdatingChannel_ = false;
    bool isUpdatingRecent_ = false;
    bool isUpdatingSettings_ = false;
    uint64_t drawnRevision_ = 0;
    std::string shownNearby_;
    std::string shownListeners_;
    std::vector<std::wstring> shownRecent_;
    /// The alerts on screen (in the window or as notifications), by share ID.
    std::vector<uint64_t> shownAlerts_;
    std::set<uint64_t> notifiedShares_;
    bool notificationsAvailable_ = false;
    /// A share to join once heard: the app was started from a notification's Join button.
    std::optional<uint64_t> joinWhenHeard_;
    int64_t joinWhenHeardDeadline_ = 0;
    Rows rows_;
};

}  // namespace winrt::AsyncMusic::implementation

namespace winrt::AsyncMusic::factory_implementation {

struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};

}  // namespace winrt::AsyncMusic::factory_implementation
