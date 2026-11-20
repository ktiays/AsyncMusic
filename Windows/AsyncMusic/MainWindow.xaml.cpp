//
//  Created by ktiays on 2026/10/16.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "pch.h"

#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include <asyncmusic/host_clock.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>

#include "Settings.h"
#include "Text.h"

using namespace std::chrono_literals;
using namespace winrt;
using Windows::Foundation::IInspectable;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::Windows::AppNotifications;
using namespace Microsoft::Windows::AppNotifications::Builder;
using asyncmusic::GroupSession;
using asyncmusic::ShareCenter;

namespace winrt::AsyncMusic::implementation {

namespace {

/// How long an alert stays up unanswered, as on the Mac.
constexpr auto kAlertDuration = 12s;
constexpr const wchar_t* kNotificationGroup = L"shares";

hstring text(const std::string& utf8) {
    return to_hstring(utf8);
}

Brush themeBrush(const wchar_t* key) {
    return Application::Current().Resources().Lookup(box_value(key)).as<Brush>();
}

Style resourceStyle(const wchar_t* key) {
    return Application::Current().Resources().Lookup(box_value(key)).as<Style>();
}

enum class Tone { good, pending, bad, neutral };

Brush toneBrush(Tone tone) {
    switch (tone) {
    case Tone::good: return themeBrush(L"SystemFillColorSuccessBrush");
    case Tone::pending: return themeBrush(L"SystemFillColorCautionBrush");
    case Tone::bad: return themeBrush(L"SystemFillColorCriticalBrush");
    case Tone::neutral: break;
    }
    return themeBrush(L"TextFillColorTertiaryBrush");
}

const char* layoutTitle(asyncmusic::SpeakerLayout layout) {
    switch (layout) {
    case asyncmusic::SpeakerLayout::everywhere: return "Everywhere";
    case asyncmusic::SpeakerLayout::stereoPair: return "Stereo Pair";
    }
    return "Unknown";
}

const char* channelTitle(asyncmusic::SpeakerChannel channel) {
    switch (channel) {
    case asyncmusic::SpeakerChannel::full: return "Both Channels";
    case asyncmusic::SpeakerChannel::left: return "Left";
    case asyncmusic::SpeakerChannel::right: return "Right";
    }
    return "Unknown";
}

const char* roleTitle(GroupSession::Role role) {
    switch (role) {
    case GroupSession::Role::off: return "Off";
    case GroupSession::Role::leader: return "Leader";
    case GroupSession::Role::follower: return "Follower";
    }
    return "?";
}

const char* verdictTitle(asyncmusic::ClockVerdict verdict) {
    switch (verdict) {
    case asyncmusic::ClockVerdict::accepted: return "accepted";
    case asyncmusic::ClockVerdict::noReplies: return "no replies";
    case asyncmusic::ClockVerdict::slowRoundTrip: return "slow round trip";
    case asyncmusic::ClockVerdict::outlier: return "outlier";
    case asyncmusic::ClockVerdict::reset: return "reset";
    }
    return "?";
}

/// A picture of the sharing device: a laptop, a desktop, a phone or a tablet.
const wchar_t* deviceGlyph(asyncmusic::ShareDeviceKind kind) {
    switch (kind) {
    case asyncmusic::ShareDeviceKind::laptop: return L"";
    case asyncmusic::ShareDeviceKind::desktop: return L"";
    case asyncmusic::ShareDeviceKind::phone: return L"";
    case asyncmusic::ShareDeviceKind::tablet: return L"";
    case asyncmusic::ShareDeviceKind::unknown: break;
    }
    return L"";
}

std::string timeOfDay(std::chrono::system_clock::time_point date) {
    const std::time_t time = std::chrono::system_clock::to_time_t(date);
    std::tm local{};
    localtime_s(&local, &time);
    char buffer[16];
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
    return buffer;
}

std::string minutesAndSeconds(double seconds) {
    const int total = static_cast<int>(std::max(seconds, 0.0));
    return std::format("{}:{:02}", total / 60, total % 60);
}

int64_t steadyNanoseconds() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// A row of a diagnostics card: the label on the left, the returned value on the right.
TextBlock addRow(StackPanel const& panel, hstring const& label) {
    Grid row;
    row.ColumnSpacing(12);
    ColumnDefinition labelColumn;
    labelColumn.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
    ColumnDefinition valueColumn;
    valueColumn.Width(GridLengthHelper::Auto());
    row.ColumnDefinitions().Append(labelColumn);
    row.ColumnDefinitions().Append(valueColumn);
    TextBlock name;
    name.Text(label);
    TextBlock value;
    value.Foreground(themeBrush(L"TextFillColorSecondaryBrush"));
    value.TextAlignment(TextAlignment::Right);
    value.IsTextSelectionEnabled(true);
    Grid::SetColumn(value, 1);
    row.Children().Append(name);
    row.Children().Append(value);
    panel.Children().Append(row);
    return value;
}

void addHeader(StackPanel const& panel, hstring const& title) {
    TextBlock header;
    header.Text(title);
    header.Style(resourceStyle(L"BodyStrongTextBlockStyle"));
    panel.Children().Append(header);
}

Grid columns(std::initializer_list<GridLength> widths, double spacing) {
    Grid grid;
    grid.ColumnSpacing(spacing);
    for (const GridLength& width : widths) {
        ColumnDefinition column;
        column.Width(width);
        grid.ColumnDefinitions().Append(column);
    }
    return grid;
}

/// A rounded tile with a device's picture.
Border deviceTile(asyncmusic::ShareDeviceKind kind, double size) {
    Border tile;
    tile.Width(size);
    tile.Height(size);
    tile.CornerRadius(CornerRadiusHelper::FromUniformRadius(size * 0.23));
    tile.Background(themeBrush(L"SubtleFillColorSecondaryBrush"));
    FontIcon icon;
    icon.Glyph(deviceGlyph(kind));
    icon.FontSize(size * 0.45);
    icon.Foreground(themeBrush(L"AccentTextFillColorPrimaryBrush"));
    tile.Child(icon);
    return tile;
}

/// A share's name over a line about it, both cut short to fit.
StackPanel shareLabels(const std::string& name, const std::string& detail, bool large) {
    StackPanel labels;
    labels.Spacing(2);
    labels.VerticalAlignment(VerticalAlignment::Center);
    TextBlock title;
    title.Text(text(name));
    title.Style(resourceStyle(L"BodyStrongTextBlockStyle"));
    title.TextTrimming(TextTrimming::CharacterEllipsis);
    title.TextWrapping(TextWrapping::NoWrap);
    TextBlock subtitle;
    subtitle.Text(text(detail));
    subtitle.Style(resourceStyle(large ? L"SecondaryBodyStyle" : L"SecondaryCaptionStyle"));
    subtitle.TextTrimming(TextTrimming::CharacterEllipsis);
    subtitle.TextWrapping(TextWrapping::NoWrap);
    labels.Children().Append(title);
    labels.Children().Append(subtitle);
    return labels;
}

}  // namespace

MainWindow::MainWindow() {
    InitializeComponent();
    engine_ = std::make_unique<asyncmusic::windows::Engine>();
    engine_->setOnChange([this] { dirty_ = true; });
    dispatcher_ = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
    setUpWindow();
    buildDiagnostics();

    isUpdatingSettings_ = true;
    offsetSlider().Value(engine_->manualOffset());
    alertBehaviorBox().SelectedIndex(engine_->alertsEnabled() ? 0 : 1);
    isUpdatingSettings_ = false;
    isUpdatingVolume_ = true;
    volumeSlider().Value(std::round(engine_->volume() * 100));
    isUpdatingVolume_ = false;
    nameBox().Text(text(asyncmusic::windows::settings::customDeviceName().value_or("")));
    nameBox().PlaceholderText(text(engine_->session().snapshot().identity.name));

    timer_ = DispatcherQueue().CreateTimer();
    timer_.Interval(100ms);
    timer_.Tick([this](auto&&, auto&&) { tick(); });
    timer_.Start();
    alertTimer_ = DispatcherQueue().CreateTimer();
    alertTimer_.IsRepeating(false);
    alertTimer_.Interval(kAlertDuration);
    alertTimer_.Tick([this](auto&&, auto&&) {
        // Unanswered: the shares stay listed under Listen.
        alertCard().Visibility(Visibility::Collapsed);
        if (engine_) engine_->shares().dismissAlerts();
    });

    // Showing the window (or bringing it back) counts as looking at the list of shares.
    Activated([this](auto&&, WindowActivatedEventArgs const& args) {
        if (args.WindowActivationState() != WindowActivationState::Deactivated && engine_ && alertCard().Visibility() != Visibility::Visible) {
            engine_->shares().refresh();
        }
    });
    Closed([this](auto&&, auto&&) {
        timer_.Stop();
        alertTimer_.Stop();
        if (notificationsAvailable_) {
            try {
                AppNotificationManager::Default().RemoveAllAsync();
                AppNotificationManager::Default().Unregister();
            } catch (hresult_error const&) {
            }
        }
        engine_.reset();
    });
    show(Page::main);
    tick();
    // Not from the constructor: these take references to the window.
    dispatcher_.TryEnqueue([this] {
        setUpNotifications();
        openFileFromCommandLine();
    });
}

/// `AsyncMusic.exe <audio file>` (as with "Open with"): Share, with that file chosen.
void MainWindow::openFileFromCommandLine() {
    int count = 0;
    LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (arguments == nullptr) return;
    std::wstring path = count >= 2 ? arguments[1] : L"";
    LocalFree(arguments);
    const DWORD attributes = path.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return;
    requestMode(Mode::share);
    engine_->shareFile(path);
}

void MainWindow::setUpWindow() {
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(titleBar());
    auto window = AppWindow();
    window.TitleBar().PreferredHeightOption(Microsoft::UI::Windowing::TitleBarHeightOption::Tall);

    // Size the window in effective pixels for the monitor it opens on.
    HWND handle = nullptr;
    this->try_as<::IWindowNative>()->get_WindowHandle(&handle);
    const double scale = (handle != nullptr ? GetDpiForWindow(handle) : 96) / 96.0;
    window.Resize({static_cast<int32_t>(760 * scale), static_cast<int32_t>(600 * scale)});
    if (auto presenter = window.Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>()) {
        presenter.PreferredMinimumWidth(static_cast<int32_t>(640 * scale));
        presenter.PreferredMinimumHeight(static_cast<int32_t>(480 * scale));
    }
}

/// Alerts for windows not in front go out as Windows notifications with a Join button. The app
/// is unpackaged, so it registers itself (with its executable) as the notifications' handler;
/// a click while it runs arrives here, one after it quit starts it again.
void MainWindow::setUpNotifications() {
    try {
        if (!AppNotificationManager::IsSupported()) return;
        auto manager = AppNotificationManager::Default();
        manager.NotificationInvoked([weak = get_weak()](auto&&, AppNotificationActivatedEventArgs const& args) {
            if (auto self = weak.get()) self->handleNotification(args.Arguments());
        });
        manager.Register();
        notificationsAvailable_ = true;
        // Started by a click on a notification from an earlier run.
        const auto activation = Microsoft::Windows::AppLifecycle::AppInstance::GetCurrent().GetActivatedEventArgs();
        if (activation && activation.Kind() == Microsoft::Windows::AppLifecycle::ExtendedActivationKind::AppNotification) {
            handleNotification(activation.Data().as<AppNotificationActivatedEventArgs>().Arguments());
        }
    } catch (hresult_error const& error) {
        OutputDebugStringW((L"AsyncMusic: notifications unavailable: " + error.message() + L"\n").c_str());
        notificationsAvailable_ = false;
    }
}

void MainWindow::handleNotification(Windows::Foundation::Collections::IMap<hstring, hstring> const& arguments) {
    const hstring action = arguments.HasKey(L"action") ? arguments.Lookup(L"action") : hstring();
    const hstring share = arguments.HasKey(L"share") ? arguments.Lookup(L"share") : hstring();
    const auto run = [weak = get_weak(), action, share] {
        auto self = weak.get();
        if (!self || !self->engine_) return;
        if (action == L"join" && !share.empty()) {
            const uint64_t id = std::wcstoull(share.c_str(), nullptr, 10);
            const auto state = self->engine_->shares().state();
            const bool heard = std::any_of(state.nearby.begin(), state.nearby.end(), [&](const ShareCenter::Share& item) { return item.id == id; });
            if (heard) {
                self->engine_->shares().join(id);
            } else {
                // Just started, or the share is gone (the center ignores shares it hasn't
                // heard): wait a little for it to be heard.
                self->joinWhenHeard_ = id;
                self->joinWhenHeardDeadline_ = steadyNanoseconds() + 8'000'000'000;
            }
            self->alertCard().Visibility(Visibility::Collapsed);
        } else {
            self->restore();
        }
        self->dirty_ = true;
    };
    // Clicks arrive on a background thread.
    if (dispatcher_.HasThreadAccess()) {
        run();
    } else {
        dispatcher_.TryEnqueue(run);
    }
}

void MainWindow::buildDiagnostics() {
    addHeader(generalSection(), L"General");
    rows_.role = addRow(generalSection(), L"Role");
    rows_.device = addRow(generalSection(), L"Device");
    rows_.deviceID = addRow(generalSection(), L"Device ID");
    rows_.status = addRow(generalSection(), L"Status");
    rows_.mode = addRow(generalSection(), L"Mode");
    rows_.discovery = addRow(generalSection(), L"Share discovery");
    rows_.nearby = addRow(generalSection(), L"Shares nearby");

    addHeader(leaderSection(), L"Sharing");
    rows_.followers = addRow(leaderSection(), L"Followers");
    rows_.members = addRow(leaderSection(), L"Members");
    rows_.clockPort = addRow(leaderSection(), L"Clock port (UDP)");
    rows_.announcing = addRow(leaderSection(), L"Announced");

    addHeader(estimateSection(), L"Clock");
    rows_.connectedTo = addRow(estimateSection(), L"Connected to");
    rows_.offset = addRow(estimateSection(), L"Offset");
    rows_.skew = addRow(estimateSection(), L"Skew");
    rows_.leaderClock = addRow(estimateSection(), L"Leader clock");
    rows_.leaderClock.FontFamily(FontFamily(L"Cascadia Mono, Consolas"));
    rows_.fitJitter = addRow(estimateSection(), L"Fit jitter (RMS)");
    rows_.minimumRoundTrip = addRow(estimateSection(), L"Min RTT");
    rows_.asymmetry = addRow(estimateSection(), L"Asymmetry bound");
    rows_.rounds = addRow(estimateSection(), L"Rounds");
    rows_.lastRound = addRow(estimateSection(), L"Last round");

    addHeader(playbackSection(), L"Speakers and Playback");
    rows_.layout = addRow(playbackSection(), L"Layout");
    rows_.channel = addRow(playbackSection(), L"This device plays");
    rows_.now = addRow(playbackSection(), L"Now");
    rows_.position = addRow(playbackSection(), L"Position");
    rows_.scheduleError = addRow(playbackSection(), L"Schedule error");
    rows_.correction = addRow(playbackSection(), L"Rate correction");
    rows_.repositions = addRow(playbackSection(), L"Repositions");
    rows_.gaps = addRow(playbackSection(), L"Stream gaps");
    rows_.level = addRow(playbackSection(), L"Output level");
    rows_.buffered = addRow(playbackSection(), L"Buffered ahead");

    addHeader(outputSection(), L"Output");
    rows_.outputDevice = addRow(outputSection(), L"Device");
    rows_.outputState = addRow(outputSection(), L"State");
    rows_.sampleRate = addRow(outputSection(), L"Sample rate");
    rows_.buffer = addRow(outputSection(), L"Buffer");
    rows_.streamLatency = addRow(outputSection(), L"Stream latency");
    rows_.timestampJitter = addRow(outputSection(), L"Timestamp jitter");
    rows_.volume = addRow(outputSection(), L"Volume");
}

// MARK: - Navigation

void MainWindow::show(Page page) {
    page_ = page;
    titleBar().IsBackButtonVisible(page != Page::main);
    modeBar().Visibility(page == Page::main ? Visibility::Visible : Visibility::Collapsed);
    settingsButton().Visibility(page == Page::main ? Visibility::Visible : Visibility::Collapsed);
    settingsPage().Visibility(page == Page::settings ? Visibility::Visible : Visibility::Collapsed);
    diagnosticsPage().Visibility(page == Page::diagnostics ? Visibility::Visible : Visibility::Collapsed);
    if (page == Page::main && engine_) engine_->shares().refresh();
    dirty_ = true;
    drawnRevision_ = 0;
}

void MainWindow::OnBack(TitleBar const&, IInspectable const&) {
    show(page_ == Page::diagnostics ? Page::settings : Page::main);
}

void MainWindow::OnShowSettings(IInspectable const&, RoutedEventArgs const&) {
    show(Page::settings);
}

void MainWindow::OnShowDiagnostics(IInspectable const&, RoutedEventArgs const&) {
    show(Page::diagnostics);
}

void MainWindow::OnModeChanged(SelectorBar const& sender, SelectorBarSelectionChangedEventArgs const&) {
    if (isUpdatingMode_ || !engine_) return;
    requestMode(sender.SelectedItem() == shareItem() ? Mode::share : Mode::listen);
}

/// Switches modes, first asking when that would end a share being listened to or given.
void MainWindow::requestMode(Mode mode) {
    const auto state = engine_->shares().state();
    if (mode == pendingMode_.value_or(state.mode)) return;
    if (state.switchInterrupts(mode)) {
        // The selector stays put until the switch is confirmed.
        dirty_ = true;
        confirmModeSwitch(mode);
        return;
    }
    pendingMode_ = mode;
    engine_->shares().setMode(mode);
    if (mode == Mode::listen) engine_->shares().refresh();
    dirty_ = true;
}

fire_and_forget MainWindow::confirmModeSwitch(Mode mode) {
    if (isConfirmingMode_) co_return;
    isConfirmingMode_ = true;
    auto strong = get_strong();
    const auto state = engine_->shares().state();
    std::string message;
    if (mode == Mode::share) {
        message = std::format("You’ll stop listening to {}. A PC either listens or shares, not both at once.", state.joined ? state.joined->info.name : "the share");
    } else {
        const size_t count = state.listeners.size();
        message = count == 0 ? "Listening ends this share." : std::format("{} {} listening to you will be disconnected.", count, count == 1 ? "device" : "devices");
    }
    ContentDialog dialog;
    dialog.XamlRoot(Content().XamlRoot());
    dialog.Style(resourceStyle(L"DefaultContentDialogStyle"));
    dialog.Title(box_value(mode == Mode::share ? L"Start sharing from this PC?" : L"Stop sharing?"));
    dialog.Content(box_value(text(message)));
    dialog.PrimaryButtonText(mode == Mode::share ? L"Leave and Share" : L"Stop and Listen");
    dialog.CloseButtonText(mode == Mode::share ? L"Keep Listening" : L"Keep Sharing");
    dialog.DefaultButton(ContentDialogButton::Primary);
    const ContentDialogResult result = co_await dialog.ShowAsync();
    isConfirmingMode_ = false;
    if (result == ContentDialogResult::Primary && engine_) {
        pendingMode_ = mode;
        engine_->shares().setMode(mode);
        if (mode == Mode::listen) engine_->shares().refresh();
    }
    dirty_ = true;
}

// MARK: - Actions

void MainWindow::OnLeave(IInspectable const&, RoutedEventArgs const&) {
    engine_->shares().leave();
}

void MainWindow::OnChannelChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (isUpdatingChannel_ || !engine_) return;
    const int index = channelPicker().SelectedIndex();
    if (index < 0) return;
    engine_->shares().requestChannel(index == 0 ? asyncmusic::SpeakerChannel::left : asyncmusic::SpeakerChannel::right);
    dirty_ = true;
}

void MainWindow::OnVolumeChanged(IInspectable const&, Controls::Primitives::RangeBaseValueChangedEventArgs const& args) {
    if (isUpdatingVolume_ || !engine_) return;
    engine_->setVolume(args.NewValue() / 100);
}

void MainWindow::OnChooseFile(IInspectable const&, RoutedEventArgs const&) {
    if (const auto path = pickAudioFile()) engine_->shareFile(*path);
}

void MainWindow::OnRecentSelected(IInspectable const&, SelectionChangedEventArgs const&) {
    if (isUpdatingRecent_ || !engine_) return;
    const int index = recentList().SelectedIndex();
    if (index < 0 || index >= static_cast<int>(shownRecent_.size())) return;
    const std::wstring& path = shownRecent_[static_cast<size_t>(index)];
    if (engine_->sharedFile() != path) engine_->shareFile(path);
}

void MainWindow::OnLayoutChanged(IInspectable const& sender, SelectionChangedEventArgs const&) {
    if (isUpdatingLayout_ || !engine_) return;
    const int index = sender.as<RadioButtons>().SelectedIndex();
    if (index < 0) return;
    engine_->shares().setLayout(index == 1 ? asyncmusic::SpeakerLayout::stereoPair : asyncmusic::SpeakerLayout::everywhere);
    dirty_ = true;
}

void MainWindow::OnStartSharing(IInspectable const&, RoutedEventArgs const&) {
    engine_->shares().startSharing();
}

void MainWindow::OnStopSharing(IInspectable const&, RoutedEventArgs const&) {
    engine_->shares().stopSharing();
}

/// Asks for an audio file with the system's file dialog.
std::optional<std::wstring> MainWindow::pickAudioFile() {
    com_ptr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put())))) return std::nullopt;
    const COMDLG_FILTERSPEC filters[] = {
        {L"Audio files", L"*.mp3;*.m4a;*.aac;*.wav;*.flac;*.aif;*.aiff;*.wma;*.caf"},
        {L"All files", L"*.*"},
    };
    dialog->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
    dialog->SetTitle(L"Choose Audio File");
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
    HWND owner = nullptr;
    this->try_as<::IWindowNative>()->get_WindowHandle(&owner);
    if (FAILED(dialog->Show(owner))) return std::nullopt;
    com_ptr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(item.put())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
    std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

void MainWindow::OnOffsetChanged(IInspectable const&, Controls::Primitives::RangeBaseValueChangedEventArgs const& args) {
    if (isUpdatingSettings_ || !engine_) return;
    engine_->setManualOffset(args.NewValue());
    dirty_ = true;
}

void MainWindow::OnAlertBehaviorChanged(IInspectable const&, SelectionChangedEventArgs const&) {
    if (isUpdatingSettings_ || !engine_) return;
    const int index = alertBehaviorBox().SelectedIndex();
    if (index >= 0) engine_->setAlertsEnabled(index == 0);
    dirty_ = true;
}

void MainWindow::OnRename(IInspectable const&, RoutedEventArgs const&) {
    std::string name = to_string(nameBox().Text());
    name.erase(0, name.find_first_not_of(" \t"));
    name.erase(name.find_last_not_of(" \t") + 1);
    engine_->rename(name);
    nameBox().Text(text(name));
    nameBox().PlaceholderText(text(engine_->session().snapshot().identity.name));
    dirty_ = true;
}

void MainWindow::OnNameKeyDown(IInspectable const& sender, Input::KeyRoutedEventArgs const& args) {
    if (args.Key() == Windows::System::VirtualKey::Enter) {
        OnRename(sender, nullptr);
        args.Handled(true);
    }
}

void MainWindow::OnCloseAlert(IInspectable const&, RoutedEventArgs const&) {
    alertTimer_.Stop();
    alertCard().Visibility(Visibility::Collapsed);
    engine_->shares().dismissAlerts();
}

void MainWindow::OnClearLog(IInspectable const&, RoutedEventArgs const&) {
    engine_->session().clearLog();
}

void MainWindow::OnCopyReport(IInspectable const&, RoutedEventArgs const&) {
    Windows::ApplicationModel::DataTransfer::DataPackage package;
    package.SetText(text(report()));
    Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
}

// MARK: - Window state

bool MainWindow::isMinimized() {
    const auto presenter = AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>();
    return presenter && presenter.State() == Microsoft::UI::Windowing::OverlappedPresenterState::Minimized;
}

/// Whether the window is where the user looks: in front and not minimized.
bool MainWindow::isInFront() {
    HWND handle = nullptr;
    this->try_as<::IWindowNative>()->get_WindowHandle(&handle);
    return handle != nullptr && GetForegroundWindow() == handle && !IsIconic(handle);
}

void MainWindow::restore() {
    if (auto presenter = AppWindow().Presenter().try_as<Microsoft::UI::Windowing::OverlappedPresenter>();
        presenter && presenter.State() == Microsoft::UI::Windowing::OverlappedPresenterState::Minimized) {
        presenter.Restore();
    }
    Activate();
    HWND handle = nullptr;
    this->try_as<::IWindowNative>()->get_WindowHandle(&handle);
    if (handle != nullptr) SetForegroundWindow(handle);
}

// MARK: - Refresh

void MainWindow::tick() {
    if (!engine_) return;
    // A glitch in drawing must never take the app, and with it the group's audio, down: an
    // exception escaping this timer would end the process.
    try {
        const ShareCenter::State shares = engine_->shares().state();
        // Alerts go out even while minimized (as notifications).
        refreshAlerts(shares);
        if (joinWhenHeard_) {
            const bool heard = std::any_of(shares.nearby.begin(), shares.nearby.end(), [&](const ShareCenter::Share& share) { return share.id == *joinWhenHeard_; });
            if (heard) {
                engine_->shares().join(*joinWhenHeard_);
                joinWhenHeard_.reset();
            } else if (steadyNanoseconds() > joinWhenHeardDeadline_) {
                // The share ended before the click: show what is still around instead.
                joinWhenHeard_.reset();
                restore();
            }
        }
        // Nothing to draw while minimized; the engine plays on, and everything is redrawn on
        // restore.
        if (isMinimized()) {
            dirty_ = true;
            return;
        }
        const GroupSession::Snapshot session = engine_->session().snapshot();
        if (dirty_.exchange(false) || shares.revision != drawnShareRevision_) {
            drawnShareRevision_ = shares.revision;
            refresh(shares, session);
        }
        refreshLive(session);
    } catch (hresult_error const& error) {
        OutputDebugStringW((L"AsyncMusic: drawing failed: " + error.message() + L"\n").c_str());
    }
}

void MainWindow::refresh(const ShareCenter::State& shares, const GroupSession::Snapshot& session) {
    titleBar().Subtitle(text(shares.deviceName));

    // The mode: the one asked for until the share center has applied it.
    if (pendingMode_ && *pendingMode_ == shares.mode) pendingMode_.reset();
    const Mode mode = pendingMode_.value_or(shares.mode);
    const auto selected = mode == Mode::share ? shareItem() : listenItem();
    if (modeBar().SelectedItem() != selected) {
        isUpdatingMode_ = true;
        modeBar().SelectedItem(selected);
        isUpdatingMode_ = false;
    }

    const bool main = page_ == Page::main;
    const bool listening = main && mode == Mode::listen;
    const bool hasShares = shares.joined.has_value() || !shares.nearbyOthers().empty();
    listenEmptyPage().Visibility(listening && !hasShares ? Visibility::Visible : Visibility::Collapsed);
    listenPage().Visibility(listening && hasShares ? Visibility::Visible : Visibility::Collapsed);
    sharePage().Visibility(main && mode == Mode::share && !shares.isSharing ? Visibility::Visible : Visibility::Collapsed);
    sharingPage().Visibility(main && mode == Mode::share && shares.isSharing ? Visibility::Visible : Visibility::Collapsed);

    networkInfoBar().IsOpen(main && !shares.discoveryError.empty());
    networkInfoBar().Message(text(shares.discoveryError));

    if (listening) refreshListen(shares, session);
    if (main && mode == Mode::share) refreshShare(shares);
    if (page_ == Page::settings) offsetValue().Text(text(std::format("{:+.1f} ms", engine_->manualOffset())));
    if (page_ == Page::diagnostics) refreshDiagnostics(shares, session);
}

void MainWindow::refreshListen(const ShareCenter::State& shares, const GroupSession::Snapshot&) {
    listenEmptyText().Text(engine_->alertsEnabled()
            ? L"When a Mac, PC or phone on this network starts sharing audio, it appears here and you’ll get an alert asking whether to join."
            : L"When a Mac, PC or phone on this network starts sharing audio, it appears here.");

    nowPlayingCard().Visibility(shares.joined ? Visibility::Visible : Visibility::Collapsed);
    if (const auto& joined = shares.joined) {
        joinedName().Text(text(joined->info.name));
        joinedSummary().Text(text(joined->summary()));
        nowPlayingIcon().Opacity(shares.isPlaying ? 1.0 : 0.6);
        // A badge only while this PC plays one side.
        const bool oneSide = shares.channel != asyncmusic::SpeakerChannel::full;
        channelBadge().Visibility(oneSide ? Visibility::Visible : Visibility::Collapsed);
        channelBadgeText().Text(shares.channel == asyncmusic::SpeakerChannel::left ? L"L" : L"R");
        ToolTipService::SetToolTip(channelBadge(), box_value(text(channelTitle(shares.channel))));
        // A stereo pair lets this PC pick its side; neither is selected while waiting for the pair.
        const bool stereo = shares.joinedLayout == asyncmusic::SpeakerLayout::stereoPair;
        playsAsPanel().Visibility(stereo ? Visibility::Collapsed : Visibility::Visible);
        channelPanel().Visibility(stereo ? Visibility::Visible : Visibility::Collapsed);
        stereoFootnote().Visibility(stereo ? Visibility::Visible : Visibility::Collapsed);
        const int side = shares.channel == asyncmusic::SpeakerChannel::left ? 0 : shares.channel == asyncmusic::SpeakerChannel::right ? 1 : -1;
        if (channelPicker().SelectedIndex() != side) {
            isUpdatingChannel_ = true;
            channelPicker().SelectedIndex(side);
            isUpdatingChannel_ = false;
        }
        hstring sync = L"Connecting…";
        Tone tone = Tone::pending;
        switch (shares.syncStatus) {
        case ShareCenter::SyncStatus::syncing:
            sync = L"In sync";
            tone = Tone::good;
            break;
        case ShareCenter::SyncStatus::reconnecting: sync = L"Reconnecting…"; break;
        case ShareCenter::SyncStatus::failed:
            sync = L"Connection failed";
            tone = Tone::bad;
            break;
        case ShareCenter::SyncStatus::connecting: break;
        }
        syncText().Text(sync);
        syncDot().Fill(toneBrush(tone));
        const double volume = std::round(engine_->volume() * 100);
        if (std::abs(volumeSlider().Value() - volume) >= 1) {
            isUpdatingVolume_ = true;
            volumeSlider().Value(volume);
            isUpdatingVolume_ = false;
        }
        const auto output = engine_->output().status();
        outputInfoBar().IsOpen(!output.error.empty());
        outputInfoBar().Message(text(output.error));
    }
    refreshNearby(shares);
}

/// The shares nearby other than the one joined, as cards with a Join button; rebuilt only when
/// something about them changed.
void MainWindow::refreshNearby(const ShareCenter::State& shares) {
    const auto others = shares.nearbyOthers();
    nearbySection().Visibility(others.empty() ? Visibility::Collapsed : Visibility::Visible);
    nearbyTitle().Text(shares.joined ? L"Also Sharing Nearby" : L"Sharing Nearby");
    std::string signature;
    for (const auto& share : others) {
        signature += std::format("{}|{}|{}|{};", share.id, share.info.name, share.summary(), static_cast<int>(share.info.deviceKind));
    }
    if (signature == shownNearby_) return;
    shownNearby_ = signature;

    auto cards = single_threaded_observable_vector<IInspectable>();
    for (const auto& share : others) {
        Border card;
        card.Style(resourceStyle(L"CardBorderStyle"));
        StackPanel content;
        content.Spacing(12);
        content.Children().Append(deviceTile(share.info.deviceKind, 44));
        content.Children().Append(shareLabels(share.info.name, share.summary(), true));
        Button join;
        join.Content(box_value(L"Join"));
        join.Style(resourceStyle(L"AccentButtonStyle"));
        join.HorizontalAlignment(HorizontalAlignment::Stretch);
        Automation::AutomationProperties::SetName(join, text("Join " + share.info.name));
        const uint64_t id = share.id;
        join.Click([this, id](auto&&, auto&&) {
            if (engine_) engine_->shares().join(id);
        });
        content.Children().Append(join);
        card.Child(content);
        cards.Append(card);
    }
    nearbyRepeater().ItemsSource(cards);
}

void MainWindow::refreshShare(const ShareCenter::State& shares) {
    refreshLayoutPickers(shares.layout);
    if (shares.isSharing) {
        sharingSource().Text(text(shares.source ? shares.source->name : "Audio"));
        sharingDetail().Text(text(shares.shareProblem.empty() ? "Seen as “" + shares.deviceName + "”" : shares.shareProblem));
        listenersTitle().Text(shares.listeners.empty() ? hstring(L"Listening") : text(std::format("Listening · {}", shares.listeners.size())));
        refreshListeners(shares);
        return;
    }

    refreshRecentFiles();
    const bool loading = engine_->isLoadingTrack();
    const std::string error = engine_->loadError();
    sourceDetail().Visibility(shares.source ? Visibility::Visible : Visibility::Collapsed);
    sourceEmpty().Visibility(shares.source ? Visibility::Collapsed : Visibility::Visible);
    if (!shares.source) return;
    sourceName().Text(text(shares.source->name));
    std::string subtitle = "Audio file";
    if (loading) {
        subtitle = "Loading…";
    } else if (!error.empty()) {
        subtitle = error;
    } else if (const auto track = engine_->session().snapshot().selectedTrack; track && track->duration > 0) {
        subtitle = "Audio file · " + minutesAndSeconds(track->duration);
    }
    sourceSubtitle().Text(text(subtitle));
    sourceSubtitle().Foreground(error.empty() || loading ? themeBrush(L"TextFillColorSecondaryBrush") : themeBrush(L"SystemFillColorCriticalBrush"));
    sourceLoading().IsActive(loading);
    sourceIcon().Visibility(loading ? Visibility::Collapsed : Visibility::Visible);
    startSharingButton().IsEnabled(error.empty() || loading);
}

/// The recent files in the sidebar, with the one chosen selected.
void MainWindow::refreshRecentFiles() {
    const std::vector<std::wstring> files = asyncmusic::windows::settings::recentFiles();
    isUpdatingRecent_ = true;
    if (files != shownRecent_) {
        shownRecent_ = files;
        recentList().Items().Clear();
        for (const std::wstring& path : files) {
            const size_t slash = path.find_last_of(L"\\/");
            std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
            const std::wstring folder = slash == std::wstring::npos ? L"" : path.substr(0, slash);
            const size_t dot = name.find_last_of(L'.');
            if (dot != std::wstring::npos && dot > 0) name.erase(dot);
            Grid row = columns({GridLengthHelper::Auto(), GridLengthHelper::FromValueAndType(1, GridUnitType::Star)}, 12);
            row.Padding(ThicknessHelper::FromLengths(0, 6, 0, 6));
            FontIcon icon;
            icon.Glyph(L"");
            icon.FontSize(16);
            icon.Foreground(themeBrush(L"TextFillColorSecondaryBrush"));
            StackPanel labels;
            labels.Spacing(1);
            TextBlock title;
            title.Text(hstring(name));
            title.TextTrimming(TextTrimming::CharacterEllipsis);
            TextBlock caption;
            caption.Text(hstring(folder));
            caption.Style(resourceStyle(L"SecondaryCaptionStyle"));
            caption.TextWrapping(TextWrapping::NoWrap);
            caption.TextTrimming(TextTrimming::CharacterEllipsis);
            labels.Children().Append(title);
            labels.Children().Append(caption);
            Grid::SetColumn(labels, 1);
            row.Children().Append(icon);
            row.Children().Append(labels);
            ListViewItem item;
            item.Content(row);
            ToolTipService::SetToolTip(item, box_value(hstring(path)));
            Automation::AutomationProperties::SetName(item, hstring(name));
            recentList().Items().Append(item);
        }
    }
    noRecentText().Visibility(files.empty() ? Visibility::Visible : Visibility::Collapsed);
    int selected = -1;
    if (const auto file = engine_->sharedFile()) {
        for (size_t i = 0; i < files.size(); ++i) {
            if (_wcsicmp(files[i].c_str(), file->c_str()) == 0) selected = static_cast<int>(i);
        }
    }
    if (recentList().SelectedIndex() != selected) recentList().SelectedIndex(selected);
    isUpdatingRecent_ = false;
}

void MainWindow::refreshLayoutPickers(asyncmusic::SpeakerLayout layout) {
    const int index = layout == asyncmusic::SpeakerLayout::stereoPair ? 1 : 0;
    isUpdatingLayout_ = true;
    for (const RadioButtons& picker : {setupLayout(), sharingLayout()}) {
        if (picker.SelectedIndex() != index) picker.SelectedIndex(index);
    }
    isUpdatingLayout_ = false;
}

/// Who listens, with the channel each plays when the layout splits them; rebuilt only when that
/// changed.
void MainWindow::refreshListeners(const ShareCenter::State& shares) {
    std::string signature;
    for (const auto& listener : shares.listeners) {
        signature += std::format("{}|{}|{};", listener.id, listener.name, listener.channel ? static_cast<int>(*listener.channel) : -1);
    }
    if (signature == shownListeners_ && listenersCard().Children().Size() > 0) return;
    shownListeners_ = signature;
    listenersCard().Children().Clear();
    if (shares.listeners.empty()) {
        TextBlock none;
        none.Text(L"No one has joined yet.");
        none.Style(resourceStyle(L"SecondaryBodyStyle"));
        none.Margin(ThicknessHelper::FromLengths(16, 14, 16, 14));
        listenersCard().Children().Append(none);
        return;
    }
    for (const auto& listener : shares.listeners) {
        if (listenersCard().Children().Size() > 0) {
            Shapes::Rectangle divider;
            divider.Style(resourceStyle(L"DividerStyle"));
            divider.Margin(ThicknessHelper::FromLengths(48, 0, 0, 0));
            listenersCard().Children().Append(divider);
        }
        Grid row = columns({GridLengthHelper::FromPixels(20), GridLengthHelper::FromValueAndType(1, GridUnitType::Star), GridLengthHelper::Auto()}, 12);
        row.Padding(ThicknessHelper::FromLengths(16, 12, 16, 12));
        FontIcon icon;
        icon.Glyph(L"");
        icon.FontSize(16);
        icon.Foreground(themeBrush(L"TextFillColorSecondaryBrush"));
        TextBlock name;
        name.Text(text(listener.name));
        name.TextTrimming(TextTrimming::CharacterEllipsis);
        Grid::SetColumn(name, 1);
        row.Children().Append(icon);
        row.Children().Append(name);
        if (listener.channel) {
            TextBlock channel;
            channel.Text(text(channelTitle(*listener.channel)));
            channel.Foreground(themeBrush(L"TextFillColorSecondaryBrush"));
            Grid::SetColumn(channel, 2);
            row.Children().Append(channel);
        }
        listenersCard().Children().Append(row);
    }
}

// MARK: - Alerts

/// Shows new shares nearby: in the window while it is in front, as notifications otherwise.
/// Both close when the share center drops the alerts (answered, dismissed, timed out, or the
/// list opened).
void MainWindow::refreshAlerts(const ShareCenter::State& shares) {
    std::vector<uint64_t> ids;
    for (const auto& alert : shares.alerts) ids.push_back(alert.id);
    if (ids == shownAlerts_) return;
    const bool added = std::any_of(ids.begin(), ids.end(), [&](uint64_t id) { return std::find(shownAlerts_.begin(), shownAlerts_.end(), id) == shownAlerts_.end(); });
    shownAlerts_ = ids;
    removeNotifications(std::set<uint64_t>(ids.begin(), ids.end()));
    if (ids.empty()) {
        alertTimer_.Stop();
        alertCard().Visibility(Visibility::Collapsed);
        return;
    }
    const bool cardShown = alertCard().Visibility() == Visibility::Visible;
    if (added) {
        if (isInFront() || !notificationsAvailable_) {
            showAlertCard(shares.alerts);
            if (!isInFront()) {
                HWND handle = nullptr;
                this->try_as<::IWindowNative>()->get_WindowHandle(&handle);
                FLASHWINFO flash{sizeof(flash), handle, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
                FlashWindowEx(&flash);
            }
        } else {
            std::vector<ShareCenter::Share> fresh;
            for (const auto& alert : shares.alerts) {
                if (notifiedShares_.count(alert.id) == 0) fresh.push_back(alert);
            }
            showNotifications(fresh);
            if (cardShown) showAlertCard(shares.alerts);
        }
        alertTimer_.Stop();
        alertTimer_.Start();
    } else if (cardShown) {
        showAlertCard(shares.alerts);
    }
}

void MainWindow::showAlertCard(const std::vector<ShareCenter::Share>& alerts) {
    constexpr size_t kMaximumRows = 4;
    alertTitle().Text(alerts.size() == 1 ? hstring(L"Sharing Nearby") : text(std::format("{} Shares Nearby", alerts.size())));
    alertRows().Children().Clear();
    for (size_t i = 0; i < alerts.size() && i < kMaximumRows; ++i) {
        const auto& share = alerts[i];
        Grid row = columns({GridLengthHelper::Auto(), GridLengthHelper::FromValueAndType(1, GridUnitType::Star), GridLengthHelper::Auto()}, 12);
        Border tile = deviceTile(share.info.deviceKind, 44);
        StackPanel labels = shareLabels(share.info.name, "Sharing " + share.summary(), false);
        Grid::SetColumn(labels, 1);
        Button join;
        join.Content(box_value(L"Join"));
        join.Style(resourceStyle(L"AccentButtonStyle"));
        join.MinWidth(72);
        join.VerticalAlignment(VerticalAlignment::Center);
        Automation::AutomationProperties::SetName(join, text("Join " + share.info.name));
        Grid::SetColumn(join, 2);
        const uint64_t id = share.id;
        join.Click([this, id](auto&&, auto&&) {
            alertTimer_.Stop();
            alertCard().Visibility(Visibility::Collapsed);
            if (engine_) engine_->shares().join(id);
        });
        row.Children().Append(tile);
        row.Children().Append(labels);
        row.Children().Append(join);
        alertRows().Children().Append(row);
    }
    if (alerts.size() > kMaximumRows) {
        TextBlock more;
        more.Text(text(std::format("{} more in AsyncMusic", alerts.size() - kMaximumRows)));
        more.Style(resourceStyle(L"SecondaryCaptionStyle"));
        alertRows().Children().Append(more);
    }
    alertCard().Visibility(Visibility::Visible);
}

void MainWindow::showNotifications(const std::vector<ShareCenter::Share>& alerts) {
    for (const auto& share : alerts) {
        try {
            const hstring id = to_hstring(share.id);
            AppNotification notification = AppNotificationBuilder()
                                               .AddArgument(L"action", L"open")
                                               .AddText(text(share.info.name))
                                               .AddText(text("Sharing " + share.summary()))
                                               .AddButton(AppNotificationButton(L"Join").AddArgument(L"action", L"join").AddArgument(L"share", id))
                                               .SetTag(id)
                                               .SetGroup(kNotificationGroup)
                                               .BuildNotification();
            // Gone from Notification Center too once it no longer applies, even if this app
            // can't take it back.
            notification.Expiration(winrt::clock::now() + kAlertDuration + 5s);
            AppNotificationManager::Default().Show(notification);
            notifiedShares_.insert(share.id);
        } catch (hresult_error const& error) {
            OutputDebugStringW((L"AsyncMusic: notification failed: " + error.message() + L"\n").c_str());
        }
    }
}

/// Takes back the notifications of shares no longer waiting for an answer.
void MainWindow::removeNotifications(const std::set<uint64_t>& keep) {
    for (auto it = notifiedShares_.begin(); it != notifiedShares_.end();) {
        if (keep.count(*it) != 0) {
            ++it;
            continue;
        }
        try {
            AppNotificationManager::Default().RemoveByTagAndGroupAsync(to_hstring(*it), kNotificationGroup);
        } catch (hresult_error const&) {
        }
        it = notifiedShares_.erase(it);
    }
}

// MARK: - Diagnostics

void MainWindow::refreshDiagnostics(const ShareCenter::State& shares, const GroupSession::Snapshot& state) {
    rows_.role.Text(text(roleTitle(state.role)));
    rows_.device.Text(text(state.identity.name));
    rows_.deviceID.Text(text(std::format("{:016x}", state.identity.id)));
    rows_.status.Text(text(state.status));
    rows_.mode.Text(shares.mode == Mode::listen ? L"Listen" : L"Share");
    rows_.discovery.Text(text(!shares.discoveryError.empty() ? shares.discoveryError
            : shares.mode == Mode::listen ? std::format("Listening on UDP {}", asyncmusic::kShareDiscoveryPort)
            : shares.isSharing            ? "Announcing"
                                          : "Off"));
    rows_.nearby.Text(text(std::to_string(shares.nearby.size())));

    const bool leading = state.role == GroupSession::Role::leader;
    leaderSection().Visibility(leading ? Visibility::Visible : Visibility::Collapsed);
    rows_.followers.Text(text(std::to_string(state.followerCount)));
    std::string members;
    for (const auto& member : state.members) {
        members += (members.empty() ? "" : "\n") + member.name + (member.isActive ? "" : " (not responding)");
    }
    rows_.members.Text(text(members.empty() ? "–" : members));
    rows_.clockPort.Text(state.leaderPort != 0 ? text(std::to_string(state.leaderPort)) : hstring(L"–"));
    rows_.announcing.Text(text(shares.isSharing && state.leaderPort != 0 ? "As “" + state.identity.name + "”" : "–"));

    const bool following = state.role == GroupSession::Role::follower;
    estimateSection().Visibility(following ? Visibility::Visible : Visibility::Collapsed);
    chartsSection().Visibility(following && !state.rounds.empty() ? Visibility::Visible : Visibility::Collapsed);
    rows_.connectedTo.Text(text(state.connectedLeader.value_or("–") + (shares.joined ? " (" + shares.joined->address.toString() + ")" : "")));
    if (const auto& round = state.latestRound) {
        rows_.offset.Text(round->map ? text(std::format("{:.3f} ms", static_cast<double>(round->map->offsetAtLocal(round->localTime)) / 1e6)) : hstring(L"–"));
        rows_.skew.Text(round->map ? text(std::format("{:+.2f} ppm", round->map->skewPPM())) : hstring(L"–"));
        rows_.fitJitter.Text(text(std::format("{:.0f} µs", round->residualRMS / 1e3)));
        rows_.minimumRoundTrip.Text(round->minimumRoundTrip > 0 ? text(std::format("{:.2f} ms", static_cast<double>(round->minimumRoundTrip) / 1e6)) : hstring(L"–"));
        rows_.asymmetry.Text(round->minimumRoundTrip > 0 ? text(std::format("± {:.2f} ms", static_cast<double>(round->minimumRoundTrip) / 2e6)) : hstring(L"–"));
        rows_.rounds.Text(text(std::format("{} accepted · {} rejected · {} in window", round->acceptedCount, round->rejectedCount, round->windowCount)));
        rows_.lastRound.Text(text(std::format("{}/{} replies · {}", round->probesReceived, round->probesSent, verdictTitle(round->verdict))));
    } else {
        for (auto& row : {rows_.offset, rows_.skew, rows_.fitJitter, rows_.minimumRoundTrip, rows_.asymmetry, rows_.rounds, rows_.lastRound}) row.Text(L"–");
    }

    playbackSection().Visibility(state.role != GroupSession::Role::off ? Visibility::Visible : Visibility::Collapsed);
    rows_.layout.Text(text(layoutTitle(leading ? state.speakers.layout : state.remoteLayout)));
    rows_.channel.Text(text(channelTitle(state.channel)));
    rows_.now.Text(text(state.playback.isPlaying() ? engine_->session().describe(state.playback.source) + (state.isWaitingForAudio ? " (waiting for audio)" : "") : "Stopped"));

    const auto output = engine_->output().status();
    rows_.outputDevice.Text(text(output.deviceName.empty() ? "–" : output.deviceName));
    rows_.outputState.Text(text(output.isRunning ? "Running" : (output.error.empty() ? "Stopped" : output.error)));
    rows_.sampleRate.Text(output.sampleRate > 0 ? text(std::format("{:.0f} Hz", output.sampleRate)) : hstring(L"–"));
    rows_.buffer.Text(output.bufferDuration > 0 ? text(std::format("{:.1f} ms", output.bufferDuration * 1e3)) : hstring(L"–"));
    rows_.streamLatency.Text(text(std::format("{:.1f} ms", output.streamLatency * 1e3)));
    rows_.timestampJitter.Text(text(std::format("{:.0f} µs", output.timestampJitter)));
    rows_.volume.Text(text(std::format("{:.0f}% · extra delay {:+.1f} ms", engine_->volume() * 100, engine_->manualOffset())));

    // The log, newest first.
    std::string log;
    const size_t first = state.log.size() > 60 ? state.log.size() - 60 : 0;
    for (size_t i = state.log.size(); i > first; --i) {
        log += timeOfDay(state.log[i - 1].date) + "  " + state.log[i - 1].text + "\n";
    }
    logText().Text(text(log));

    if (state.revision != drawnRevision_) {
        drawnRevision_ = state.revision;
        drawCharts(state);
    }
}

/// Values that change continuously: render statistics and the leader's clock.
void MainWindow::refreshLive(const GroupSession::Snapshot& state) {
    if (page_ != Page::diagnostics) return;
    if (state.clockMap) {
        const int64_t leaderTime = state.clockMap->leaderTimeFromLocal(asyncmusic::hostClockNanoseconds());
        rows_.leaderClock.Text(text(std::format("{:03d}.{:03d} s", leaderTime / 1'000'000'000 % 1000, leaderTime / 1'000'000 % 1000)));
    } else {
        rows_.leaderClock.Text(L"–");
    }
    const asyncmusic::RenderStats stats = engine_->session().renderer().latestStats();
    rows_.position.Text(stats.isPlaying ? text(std::format("{:.3f} s", stats.mediaSeconds)) : hstring(L"–"));
    rows_.scheduleError.Text(stats.isPlaying ? text(std::format("{:+.0f} µs", stats.errorMicroseconds)) : hstring(L"–"));
    rows_.correction.Text(text(std::format("{:+.1f} ppm", stats.correctionPPM)));
    rows_.repositions.Text(text(std::to_string(stats.jumps)));
    rows_.gaps.Text(text(std::to_string(stats.gaps)));
    rows_.level.Text(!stats.isPlaying ? hstring(L"–") : stats.outputPeak > 0 ? text(std::format("{:.1f} dBFS", 20 * std::log10(stats.outputPeak))) : hstring(L"silent"));
    rows_.buffered.Text(stats.isPlaying && stats.bufferedSeconds > 0 ? text(std::format("{:.1f} s", stats.bufferedSeconds)) : hstring(L"–"));
}

void MainWindow::drawCharts(const GroupSession::Snapshot& state) {
    using namespace Microsoft::UI::Xaml::Shapes;
    const auto residual = residualChart();
    const auto roundTrip = roundTripChart();
    residual.Children().Clear();
    roundTrip.Children().Clear();
    if (state.rounds.empty()) return;
    const double width = std::max(residual.ActualWidth(), 100.0);
    const int firstIndex = state.rounds.front().index;
    const int lastIndex = std::max(state.rounds.back().index, firstIndex + 1);
    const auto x = [&](int index) { return (index - firstIndex) * (width - 8) / (lastIndex - firstIndex) + 4; };
    const auto label = [](Canvas const& canvas, const std::string& value, double left, double top) {
        TextBlock block;
        block.Text(text(value));
        block.FontSize(11);
        block.Foreground(themeBrush(L"TextFillColorTertiaryBrush"));
        Canvas::SetLeft(block, left);
        Canvas::SetTop(block, top);
        canvas.Children().Append(block);
    };

    // Residuals around the fitted line, in µs; orange for rounds the estimator rejected.
    double limit = 100;
    for (const auto& round : state.rounds) {
        if (round.residual) limit = std::max(limit, std::abs(static_cast<double>(*round.residual)) / 1e3);
    }
    const double height = residual.Height();
    Line zero;
    zero.X1(0);
    zero.X2(width);
    zero.Y1(height / 2);
    zero.Y2(height / 2);
    zero.Stroke(themeBrush(L"DividerStrokeColorDefaultBrush"));
    residual.Children().Append(zero);
    const Brush accepted = themeBrush(L"AccentFillColorDefaultBrush");
    const Brush rejected = themeBrush(L"SystemFillColorCautionBrush");
    for (const auto& round : state.rounds) {
        if (!round.residual) continue;
        Ellipse point;
        point.Width(4);
        point.Height(4);
        point.Fill(round.verdict == asyncmusic::ClockVerdict::accepted ? accepted : rejected);
        Canvas::SetLeft(point, x(round.index) - 2);
        Canvas::SetTop(point, height / 2 - static_cast<double>(*round.residual) / 1e3 / limit * (height / 2 - 4) - 2);
        residual.Children().Append(point);
    }
    label(residual, std::format("+{:.0f}", limit), 0, 0);
    label(residual, std::format("−{:.0f}", limit), 0, height - 16);

    // Best round trip per round, in ms.
    double maximum = 1;
    for (const auto& round : state.rounds) {
        if (round.best) maximum = std::max(maximum, static_cast<double>(round.best->roundTrip()) / 1e6);
    }
    maximum *= 1.1;
    const double chartHeight = roundTrip.Height();
    Polyline line;
    line.Stroke(accepted);
    line.StrokeThickness(1.5);
    for (const auto& round : state.rounds) {
        if (!round.best) continue;
        line.Points().Append(Windows::Foundation::Point{static_cast<float>(x(round.index)),
            static_cast<float>(chartHeight - static_cast<double>(round.best->roundTrip()) / 1e6 / maximum * chartHeight)});
    }
    roundTrip.Children().Append(line);
    label(roundTrip, std::format("{:.1f}", maximum), 0, 0);
}

std::string MainWindow::report() const {
    const GroupSession::Snapshot state = engine_->session().snapshot();
    const ShareCenter::State shares = engine_->shares().state();
    const auto output = engine_->output().status();
    const asyncmusic::RenderStats stats = engine_->session().renderer().latestStats();
    std::string report = "AsyncMusic diagnostics (Windows)\n";
    report += std::format("Device: {} ({:016x})\n", state.identity.name, state.identity.id);
    report += std::format("Role: {} · {} · mode {}{}\n", roleTitle(state.role), state.status, shares.mode == Mode::listen ? "Listen" : "Share",
        shares.discoveryError.empty() ? "" : " · discovery: " + shares.discoveryError);
    if (shares.joined) report += std::format("Joined: {} at {}\n", shares.joined->info.name, shares.joined->address.toString());
    if (shares.isSharing) report += std::format("Sharing: {} · {} listening\n", shares.source ? shares.source->name : "?", shares.listeners.size());
    report += std::format("Nearby: {} share(s)\n", shares.nearby.size());
    report += std::format("Output: {} · {} · {:.0f} Hz, buffer {:.1f} ms, timestamp jitter {:.0f} µs, extra delay {:+.1f} ms, volume {:.0f}%\n", output.deviceName,
        output.isRunning ? "running" : ("stopped " + output.error), output.sampleRate, output.bufferDuration * 1e3, output.timestampJitter, engine_->manualOffset(),
        engine_->volume() * 100);
    report += std::format("Playing: {}{} · channel {}\n", state.playback.isPlaying() ? engine_->session().describe(state.playback.source) : "nothing",
        state.isWaitingForAudio ? " (waiting for audio)" : "", channelTitle(state.channel));
    report += std::format("Render: playing {}, position {:.3f} s, error {:+.0f} µs, correction {:+.1f} ppm, buffered {:.1f} s, gaps {}, repositions {}, peak {:.4f}, host time {}\n",
        stats.isPlaying ? "yes" : "no", stats.mediaSeconds, stats.errorMicroseconds, stats.correctionPPM, stats.bufferedSeconds, stats.gaps, stats.jumps, stats.outputPeak,
        stats.hostTimeValid ? "valid" : "INVALID");
    report += "\nLog (oldest first):\n";
    for (const auto& line : state.log) report += timeOfDay(line.date) + "  " + line.text + "\n";
    return report;
}

}  // namespace winrt::AsyncMusic::implementation
