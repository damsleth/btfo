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
btfo          # engage 48 kHz Stereo HFP; Ctrl-C hands the headset back to A2DP
btfo status   # print what the headset reports, change nothing
btfo off      # force A2DP (recover a stuck call link)
```

While running, `btfo` keeps the link warm with an idle input IOProc (no streams enabled) and retries when the headset leaves, sleeps, or macOS drops the link—every 2 s while waiting for a headset or blocker, backing off up to 60 s after failed switches. `SIGINT`, `SIGTERM`, and `SIGHUP` release the headset back to A2DP.

Illustrative `btfo status` output:

```text
out 100 in 101 shsp 1 shen 1 shal 1 profile tsco rate 48000/48000
```

Fields: output/input CoreAudio device IDs (`out`, `in`), Stereo HFP capability/state flags (`shsp`, `shen`, `shal`, `-` if `shal` is absent), active profile (`tacl` for A2DP, `tsco` for Stereo HFP), and output/input sample rates in Hz.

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
- macOS only.

## License

MIT. See [LICENSE](LICENSE).
