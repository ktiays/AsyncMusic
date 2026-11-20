# AsyncMusic for Windows

A WinUI 3 app in C++/WinRT on top of the portable core (`../Core`), with the same Listen/Share
model as the Mac app. **Listen** (the default) hears shares announced on the network, raises an
alert with a Join button for each new one, and plays the share joined in sync with everyone
else. **Share** plays an audio file on every device that joins, as a stereo pair if you like.

| Path | What it is |
|---|---|
| `AsyncMusic/` | The app: Listen (the share joined, the others nearby), Share (a file, then who listens), share alerts, settings and diagnostics |
| `Engine/` | Windows-specific parts, plain C++: WASAPI output (`AudioOutput`), Media Foundation decoding (`MediaLoader`), registry settings, and `Engine`, which ties them to Core's `GroupSession` and `ShareCenter` |
| `Cli/` | `asyncmusic-cli`, the same engine without UI, for testing over ssh |
| `Tools/` | Build, test and remote-control scripts (below) |

## Building

Needs Visual Studio 2026 with the C++ desktop workload and the Windows 11 SDK (10.0.26100).
NuGet packages (Windows App SDK 2.5, C++/WinRT, WIL) are restored by the build script.

```bat
build.cmd [Debug|Release] [x64|ARM64]
```

or open `AsyncMusic.slnx` in Visual Studio. The app is unpackaged and self-contained:
`x64\Debug\AsyncMusic\AsyncMusic.exe` runs as is. The project compiles Core and `Engine`
straight from their folders, so new source files there are picked up automatically.

The command line tool and Core's tests build with CMake:

```bat
Tools\build-cli.cmd
build-cli\asyncmusic-cli.exe listen --seconds 30 --join-first
build-cli\asyncmusic-cli.exe join "Some Mac" --seconds 30
build-cli\asyncmusic-cli.exe join 192.168.1.20:50123 --no-audio
build-cli\asyncmusic-cli.exe share C:\Music\song.mp3 --stereo
Tools\test-core.cmd
```

## Shares, alerts and the firewall

Shares are found by UDP broadcast on port 41750 (Core's `ShareDiscovery`), not mDNS. A sharer
leads the group: UDP for the clock and TCP for the audio stream, both on ports the system
picks. The first time the app listens, Windows Defender Firewall asks whether to allow
AsyncMusic on the network; allow it for private networks, or shares nearby never arrive and
devices that see this PC's share can't reach it. (Command line tools started over ssh get no
such prompt, so their inbound traffic is dropped until a rule allows `asyncmusic-cli.exe`.)
Files are read with Media Foundation, so anything Windows can play works (MP3, AAC and ALAC in
M4A, WAV, FLAC, WMA); they are streamed to listeners as ALAC. `AsyncMusic.exe <audio file>`
(and "Open with") switches to Share with that file chosen.

A new share raises an alert unless Settings says "Only List": in the window while it is in
front, otherwise as a Windows notification with a Join button (the app registers itself as
the notifications' handler, since it is unpackaged). Joining from the notification works while
the window is minimized. Unanswered, the alert closes after 12 seconds and the share stays
listed under Listen.

While sharing or joined, the app asks Windows not to sleep. On laptops with Modern Standby
that does not stop the system from dropping off the network when the screen turns off, so
keep the screen on (or plugged in with sleep off) while playing.

## Timing on Windows

The host clock is `QueryPerformanceCounter`. `IAudioClock::GetPosition` pairs the device's
play position with the counter, from which each buffer's presentation time follows. Those
readings scatter by 100–200 µs from one callback to the next, so `AudioOutput` stamps buffers
from a line fitted through the last four seconds of readings instead (the scatter is shown in
diagnostics as timestamp jitter). With that, the renderer holds the schedule within a few
tens of microseconds over Wi-Fi.

Devices whose real latency differs from what Windows reports (Bluetooth in particular) can be
corrected with the extra delay slider in Settings.

## Developing from a Mac

The scripts assume an ssh host `edy` (override with `ASYNCMUSIC_WINDOWS_HOST`):

- `./sync.sh` copies `Core` and `Windows` to `%USERPROFILE%\src\AsyncMusic`.
- `ssh edy 'src\AsyncMusic\Windows\build.cmd'` builds there.
- ssh sessions have no desktop, so GUI apps start through
  `Tools\run-interactive.ps1 -Command <exe>`, which runs them in the signed-in user's session.
- `Tools\screenshot-remote.cmd` saves a screenshot to `%USERPROFILE%\screen.png`, and
  `Tools\ui-remote.cmd invoke <name>` / `select <name>` / `scroll <percent>` / `dump` drive
  the app through UI Automation.
- Without an Apple device sharing, `Core/build/test_host <file.wav>` on the Mac runs a leader
  and `Core/build/share_beacon share "<name>" --clock-port <its port>` announces it as a
  share; `share_beacon listen` shows what this PC announces, and `test_follower <ip> <port>`
  joins its share.
