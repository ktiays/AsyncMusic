//
//  Created by ktiays on 2026/10/15.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

import SwiftUI
#if os(macOS)
import Carbon
import SettingsKit
#endif

@main
struct AsyncMusicApp: App {
    #if os(macOS)
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate
    #endif

    var body: some Scene {
        #if os(macOS)
        // The Mac app lives in the menu bar; its panel is an AppKit window (`StatusItemController`).
        SettingsWindow(id: SettingsSectionID.windowID, groups: SettingsSectionID.groups) { section in
            SettingsContent(
                section: section,
                client: appDelegate.client,
                updateController: appDelegate.updateController,
                openDiagnostics: { appDelegate.openDiagnostics() }
            )
        }
        .defaultLaunchBehavior(.suppressed)
        .commands {
            CommandGroup(after: .appInfo) {
                Button("Check for Updates…") {
                    appDelegate.updateController.checkForUpdates()
                }
                .disabled(appDelegate.updateController.isBusy)
            }
        }
        #else
        WindowGroup {
            ContentView()
        }
        #endif
    }
}

#if os(macOS)
/// The menu bar app: a remote control for AsyncMusic Server, which it starts on launch unless the
/// user turned it off.
///
/// With its menu bar icon (the default), its window is the panel hanging from the icon and the
/// app stays out of the Dock. With the icon turned off it's an ordinary app: a titled main
/// window that stays open until closed, and a Dock icon that brings it back.
final class AppDelegate: NSObject, NSApplicationDelegate {
    let client = ServiceClient()
    private let settings = AppSettings.shared
    private var statusItem: StatusItemController?
    private var mainWindow: MainWindowController?
    private let dockIcon = DockIconPolicy()
    private var isStoppingServer = false
    private var isRelaunchingForUpdate = false

    lazy var updateController = UpdateController(
        settings: settings,
        client: client,
        willPresentAlert: { [weak self] in self?.statusItem?.dismissPanel() },
        prepareForRelaunch: { [weak self] in self?.isRelaunchingForUpdate = true }
    )

    func applicationDidFinishLaunching(_ notification: Notification) {
        dockIcon.start()
        client.start()
        let controller = StatusItemController(client: client, updateController: updateController)
        controller.onRemove = { [weak self] in self?.settings.showsMenuBarIcon = false }
        statusItem = controller
        mainWindow = MainWindowController(client: client)
        observePresentation(launching: true)
        updateController.start()
        // `-OpenPanelAtLaunch YES` opens the panel right away, for checking it while developing.
        if UserDefaults.standard.bool(forKey: "OpenPanelAtLaunch") {
            // Once the menu bar has connected the status item.
            DispatchQueue.main.asyncAfter(deadline: .now() + 2) { controller.openPanel() }
        }
    }

    private func observePresentation(launching: Bool) {
        withObservationTracking {
            applyPresentation(launching: launching)
        } onChange: { [weak self] in
            DispatchQueue.main.async { self?.observePresentation(launching: false) }
        }
    }

    private func applyPresentation(launching: Bool) {
        let showsIcon = settings.showsMenuBarIcon
        guard let statusItem, let mainWindow, launching || statusItem.isVisible != showsIcon else { return }
        statusItem.isVisible = showsIcon
        dockIcon.keepsDockIcon = !showsIcon
        if showsIcon {
            mainWindow.close()
        } else if launching {
            mainWindow.show()
        } else {
            // Turned off in Settings: the window takes the icon's place, behind Settings.
            mainWindow.showBehindFrontWindow()
        }
    }

    /// Opening the app again (from the Dock, Finder or Spotlight) shows its window.
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if settings.showsMenuBarIcon {
            if !flag { statusItem?.openPanel() }
        } else if mainWindow?.isVisible != true {
            mainWindow?.show()
        }
        return false
    }

    /// SwiftUI quits an app whose only scene is a `Window` when that window closes; this one
    /// keeps running, in the menu bar or the Dock.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        false
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        // Logging out, restarting, and shutting down already end the server's GUI session.
        if let reason = NSAppleEventManager.shared().currentAppleEvent?.paramDescriptor(forKeyword: AEKeyword(kAEQuitReason)),
           [kAEQuitAll, kAEShutDown, kAERestart, kAEReallyLogOut].contains(reason.enumCodeValue) {
            return .terminateNow
        }
        if isRelaunchingForUpdate { return .terminateNow }
        if isStoppingServer { return .terminateLater }
        guard client.isEnabled else { return .terminateNow }

        let alert = NSAlert()
        alert.messageText = "Quit AsyncMusic Server too?"
        alert.informativeText = "Keep the server running to continue listening for shares, playing audio, and sharing this Mac’s audio. If you quit the server, it starts again the next time you open AsyncMusic."
        alert.addButton(withTitle: "Quit App Only")
        alert.addButton(withTitle: "Quit App and Server")
        alert.addButton(withTitle: "Cancel").keyEquivalent = "\u{1b}"
        sender.activate()
        switch alert.runModal() {
        case .alertFirstButtonReturn:
            return .terminateNow
        case .alertSecondButtonReturn:
            isStoppingServer = true
            Task {
                do {
                    try await client.stopForQuit()
                    sender.reply(toApplicationShouldTerminate: true)
                } catch {
                    isStoppingServer = false
                    sender.reply(toApplicationShouldTerminate: false)
                    let failure = NSAlert(error: error)
                    failure.messageText = "Couldn’t quit AsyncMusic Server"
                    failure.runModal()
                }
            }
            return .terminateLater
        default:
            return .terminateCancel
        }
    }

    func openDiagnostics() {
        statusItem?.openDiagnostics()
    }
}
#endif
