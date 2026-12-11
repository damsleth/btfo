# AGENTS.md

`btfo` is one C file (`btfo.c`) that parks Bluetooth AirPods in 48 kHz Stereo
HFP through private CoreAudio properties. macOS only, no dependencies beyond
the CoreAudio and CoreFoundation frameworks. Public repo.

## Build and check

- `./build.sh` builds `./btfo` with `-O2 -Wall`; it must stay warning-free.
  `./build.sh install` copies it to `${PREFIX:-~/.local}/bin`.
- No test suite. Behaviour needs a real headset: `./btfo status` reads only;
  `./btfo` engages until Ctrl-C. Say so when a change could not be run.

## Rules

- The top comment in `btfo.c` is the canonical record of how the private
  properties behave (`shal`, the BLE mouse preference, why there is no
  rootless path). Update it with any new finding; `README.md` restates it for
  users and must agree.
- Exit must hand the headset back to A2DP (`release()`), including on
  SIGINT/SIGTERM/SIGHUP. Never leave the link in call mode.
- A failed switch audibly glitches the music. Retries after a failed switch
  back off; waiting on a missing headset or a blocker (`shal 0`) costs
  nothing and polls every 2 s. Never engage while `shal` reads 0.
- Style: KNF-ish C, tabs, return type on its own line, short comments that
  say why. Keep it one file.
- Commits: `btfo: <subject>`, body as `- ` bullets.
- `brand/` holds pixel-traced SVGs (no font dependency) and PNG exports at
  integer scales; see `brand/README.md`.
- Fake data only in docs and examples: no real device IDs, MAC addresses,
  names or `/Users/` paths.
