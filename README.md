<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="brand/btfo-reverse.svg">
    <img src="brand/btfo.svg" alt="btfo" width="184" height="64">
  </picture>
</h1>

Single-file C CLI that parks AirPods (or any Bluetooth headset reporting Stereo HFP support) in 48 kHz Stereo HFP on macOS, so an app can open the headset mic without music dropping to mono call quality. Uses the same private CoreAudio switch (`'btfo'`) as Hex.

## Quickstart

Download `btfo` from the [latest release](https://github.com/damsleth/btfo/releases/latest) (universal binary, Apple Silicon and Intel). Open Terminal and run:

```sh
cd ~/Downloads
xattr -d com.apple.quarantine btfo   # browser downloads only: the binary is unsigned
chmod +x ./btfo
./btfo
```

Skip the `xattr` line and macOS kills `btfo` with a **"btfo" Not Opened** dialog. Click **Done**, run the `xattr` line, then run `./btfo` again.

Or download from Terminal, which skips the quarantine step:

```sh
curl -fLO https://github.com/damsleth/btfo/releases/latest/download/btfo
chmod +x ./btfo
./btfo
```

## Install from source

Requires macOS and `cc` (Xcode Command Line Tools).

```sh
git clone https://github.com/damsleth/btfo && cd btfo
./build.sh                           # builds ./btfo
./build.sh install                   # installs to ~/.local/bin/btfo
PREFIX=/usr/local ./build.sh install # installs to $PREFIX/bin/btfo
```

## Usage

```sh
btfo          # follow the default microphone until Ctrl-C
btfo serve    # wait for an app to request a specific headset microphone
btfo status   # print what the headset reports, change nothing
```

In standalone mode, select the headset under **System Settings → Sound → Input**. With a USB or built-in mic selected, `btfo` waits. With multiple headsets, only the output paired with the selected mic is eligible. An existing call profile (`tsco`), an unknown profile or a busy mic also makes `btfo` wait.

An idle input IOProc keeps the link warm with no streams enabled. While waiting, `btfo` checks every two seconds and backs off up to 60 seconds after failed switches.

On an input change or `SIGINT`, `SIGTERM` or `SIGHUP`, `btfo` stops its IOProc. It requests A2DP only after its own confirmed switch and only if the paired mic is idle. If another app is using the mic or the state is uncertain, it leaves the profile alone. The old `btfo off` command refuses to reset a link because a separate process cannot tell who opened it. Stop the original process with Ctrl-C.

Illustrative `btfo status` output:

```text
out 100 in 101 shsp 1 shen 1 shal 1 profile tsco rate 48000/48000
```

Fields: output/input CoreAudio device IDs (`out`, `in`), Stereo HFP capability/state flags (`shsp`, `shen`, `shal`, `-` if `shal` is absent), active profile (`tacl` for A2DP, `tsco` for a call profile), and output/input sample rates in Hz.

## Optional helper for Yapperly

Build from source and run `./btfo serve` in a terminal. Quit any standalone `btfo` process first. The helper waits without opening a device. A compatible app can request its selected Bluetooth microphone even when the system default is different. Stop the helper with Ctrl-C.

AirPods treat the warm link as a call and use more battery. Timed mode keeps the link open between nearby recordings and releases it after the requested idle time. A profile switch can briefly interrupt playback.

### Local protocol

The helper listens for one client at a time on the Unix stream socket `btfo.sock` in the directory returned by `confstr(_CS_DARWIN_USER_TEMP_DIR)`. The socket is mode 0600. Any process running as the same user can send requests. No network listener, audio, transcripts or file paths are involved in the protocol.

- Send `prepare <input> <minutes>\n` before opening the microphone. Supply a decimal CoreAudio input device ID and 0–60 whole minutes. Wait for `ready\n` before sending another command. Only a paired, supported Bluetooth device with an idle input and a confirmed A2DP profile can be switched.
- Treat `unavailable\n`, timeout or disconnect as ordinary microphone fallback. Close the socket on timeout. A cold switch can take up to about 2.4 seconds. The helper never retries a switch on its own while the app records.
- Send `end\n` after the last overlapping recording finishes, fails or is cancelled. There is no reply. With 1–60 minutes the helper starts its idle timer. With 0 it holds the link for the connection lifetime.
- Another `prepare` on the same socket for the same input cancels the countdown and updates the idle interval. Close the socket before changing devices. Expiry, disconnection or quitting releases the hold. Each new connection needs a fresh `prepare`.

## Stuck at 24 kHz

`shal` ("stereo HFP allowed", read-only) is `bluetoothd`'s "no incompatible HID connected" flag (`kBTAudioMsgPropertyIncompatibleHidConnected`). With `shal 0`, switching still happens, but the HAL selects the 24 kHz stereo codec; `btfo` waits until the blocker clears instead of engaging at 24 kHz. `shal` is only checked at switch time, so a blocker connecting later leaves an active 48 kHz link alone.

A BLE HID is incompatible while `bluetoothd` keeps it at a 7.5 ms connection interval. `bluetoothd` moves keyboards to 15 ms automatically, but leaves third-party BLE mice (GAP appearance `0x3c2`) at 7.5 ms. That exception is a system preference; turning it off moves mice to 15 ms. It applies live, with the mouse connected. There is no path without root: `CBController`'s `hid3ppLELegacyMode` setter needs the `com.apple.bluetooth.system` entitlement, and `shal` itself is read-only.

```sh
sudo defaults write /Library/Preferences/com.apple.bluetooth \
    move3PPLEMSToLegacyMode -bool false
notifyutil -p com.apple.bluetooth.prefsChanged
```

Lowercase `com.apple.bluetooth` matters: that is the domain `bluetoothd` reads, and `cfprefsd` caches `com.apple.Bluetooth` separately even though both refer to the same file. Check with (look for `Compatible LE HID`):

```sh
log show --last 1m --predicate 'process == "bluetoothd"' | grep 'LE HID'
```

## Caveats

- Uses private, undocumented CoreAudio properties (`'btfo'`, `'shsp'`, `'shen'`, `'shal'`, `'avcp'`); can break on any macOS update.
- CoreAudio provides no exclusive ownership of the profile. A call can still start between the last check and a switch.
- macOS only.

## License

MIT. See [LICENSE](LICENSE).
