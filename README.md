# VOLimit

A true-peak limiter for voice-over with one knob. Set a **ceiling** and no peak goes over it,
while the loudness stays where it was. It is available as a VST3 on all platforms, plus an AU on macOS.

![VOLimit plugin window](docs/screenshot.png)

Most limiters push the audio up as you limit harder, so you end up judging "louder" instead of
"better". VOLimit works like a classic limiter with its threshold and ceiling dragged down
together: whatever is under the ceiling is left alone, and nothing is pushed up to meet it.
**Match** then puts back the small amount of loudness that limiting takes away.

Put it just before [VOMeter](https://github.com/kyle95wm/vo-meter). With the stray peaks already
gone, VOMeter can bring the narration up to its target with less work for its own limiter.

## Controls

| Control | What it does |
|---------|--------------|
| Ceiling | The highest true peak allowed, -24 to 0 dBTP (default -6). Double-click for the default |
| Match   | On by default. Measures the loudness lost to limiting and adds it back, up to 6 dB, *before* the limiter, so peaks still can't pass the ceiling. Off: no gain is ever added |
| Bypass  | Click-free, latency-compensated bypass, also linked to your DAW's bypass |

| Readout | Meaning |
|---------|---------|
| OUT | Output true peak per channel, with the ceiling as a red line |
| GR | Gain reduction right now (the bar). With Match on it includes the reduction of the gain Match added |
| TP MAX | Highest true peak so far. Click the meters to reset it |
| GR MAX | Most gain reduction so far. Click the meters to reset it |
| MATCH | The gain Match is adding now. Red when it's at its 6 dB limit |

## Usage tips

- **Set the ceiling from your peaks.** A take that peaks at -11 dBFS isn't touched by a -6
  ceiling. Turn the knob down until GR moves on the loud words only. 2 to 4 dB is plenty.
- **Give Match a few seconds.** It learns from speech (pauses don't count), quickly at first and
  then slowly, so it doesn't follow the voice line by line. What it learned is saved with the
  session. For an exact bounce, play a representative part of the take first.
- **If MATCH turns red**, the limiting is too heavy to make up: there isn't room under that
  ceiling for the same loudness. Raise the ceiling.
- Mono and stereo, with stereo channels linked. Latency is about 2.8 ms at 48 kHz, reported to the host.

## How it works

Input → match gain → true-peak limiter → output. Peaks between samples are found with 8×
oversampling and a 96-tap filter. The gain is fully down before a peak arrives, and the release is
automatic: quick after a single peak, slower under sustained limiting. The limiter aims 0.12 dB under the
ceiling, so other true-peak meters agree. Match compares the K-weighted (BS.1770) loudness of
input and output over the same 400 ms blocks.

The test tool can process a real file: `VOLimitTest --render take.wav -13 -15` writes
`take_VOLimit-13.wav` etc. and prints loudness and true peak.

## Install

Download the zip for your system from the
[latest release](https://github.com/kyle95wm/vo-limit/releases/latest), extract it, and run
the included installer, or copy the plugin yourself:

| OS      | Installer             | Manual location |
|---------|-----------------------|-----------------|
| macOS   | `./install.sh`        | `VOLimit.vst3` → `~/Library/Audio/Plug-Ins/VST3`, `VOLimit.component` → `~/Library/Audio/Plug-Ins/Components` |
| Windows | `install.ps1` (right-click → Run with PowerShell) | `VOLimit.vst3` → `C:\Program Files\Common Files\VST3` |
| Linux   | `./install.sh`        | `VOLimit.vst3` → `~/.vst3` |

One-line install of the latest release:

```bash
curl -fsSL https://raw.githubusercontent.com/kyle95wm/vo-limit/main/scripts/install.sh | bash
```

```powershell
# Windows, from an Administrator PowerShell
irm https://raw.githubusercontent.com/kyle95wm/vo-limit/main/scripts/install.ps1 | iex
```

**Logic Pro** only loads Audio Units, so use the AU (`install.sh` installs both). VOLimit
appears under **Audio Units → kyle95wm**, next to the other kyle95wm plugins.

**macOS note:** the builds are ad-hoc signed but not notarised. `install.sh` removes the
quarantine flag for you. If you copy the plugin by hand and macOS blocks it, run
`xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/VOLimit.vst3` (and the same for the `.component`).

## Updates

The plugin window checks this repo's GitHub Releases (at most once a day) and shows
**Update available** with a Download button when there's a newer version. You can turn off
automatic checks with the *Check automatically* box, or check by hand with *Check for updates*.
The check is a single anonymous request to `api.github.com`. Nothing else is sent.

## Building from source

You need CMake 3.22+, a C++17 compiler, and Git. JUCE is downloaded automatically.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The plugins end up in `build/VOLimit_artefacts/Release/`. Add `-DVO_LIMIT_COPY_AFTER_BUILD=ON`
to install them into your user plug-in folders after each build.

- **macOS:** Xcode or the Command Line Tools. Add `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"` for a universal build.
- **Windows:** Visual Studio 2022 or newer with the C++ workload.
- **Linux (Debian/Ubuntu):**
  ```bash
  sudo apt install build-essential cmake git libasound2-dev libjack-jackd2-dev libcurl4-openssl-dev \
    libfreetype-dev libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
    libxinerama-dev libxrandr-dev libxrender-dev libglu1-mesa-dev mesa-common-dev
  ```

Options: `-DVO_LIMIT_BUILD_AU=OFF`, `-DVO_LIMIT_BUILD_STANDALONE=ON`, `-DVO_LIMIT_JUCE_PATH=/path/to/JUCE`.

To refresh the README screenshot after changing the UI, build with
`-DVO_LIMIT_BUILD_SCREENSHOT_TOOL=ON` and run
`./build/VOLimitScreenshot_artefacts/Release/VOLimitScreenshot docs/screenshot.png`.

## Releasing

1. Push a tag: `git tag v1.0.0 && git push origin v1.0.0`
2. GitHub Actions builds Windows, macOS (universal) and Linux, runs the tests, and publishes a
   Release with the zips and install scripts. The version inside the plugin comes from the
   tag, so the update checker always compares against the right number.

## License

AGPL-3.0, as required by JUCE's open-source license. VST is a trademark of Steinberg Media Technologies GmbH.
