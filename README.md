# Rocksmith+ native for Mac

Runs the Windows version of Rocksmith+ natively on Apple Silicon. The game's x86-64 code
is recompiled ahead of time to arm64; the Windows, Direct3D and audio calls it makes are
answered by our own code on macOS. No Wine, no Rosetta, no Ubisoft Connect.

**Goal:** an installer that takes the Windows game from the player's own Steam account,
recompiles it on their Mac and leaves a normal, working online app with its own Ubisoft
sign-in. [PLAN.md](PLAN.md) says what is missing.

The repository holds only our code and the open-source recompiler. The game, anything
made from it, keys and logins never go in.

## What works

| Part | State |
|---|---|
| Start-up to the Home menu, signed in | Works, but only checked with a session taken from Ubisoft Connect, which this project no longer has |
| Own sign-in over HTTPS (`login/`) | Password sign-in worked once. Two-step codes and the saved login are built but not tried for real. Not yet seen to reach the menu |
| Graphics (D3D11 on Metal) | Menu and start-up offer draw correctly, about 50 fps |
| Sound out | Menu music confirmed in the output signal, no dropouts. Not yet listened to |
| Guitar in | Every input channel is offered to the game. Not tried in the game |
| Playing a song | Not tried |
| Installer | Not started |

## Build and run

Needs an Apple Silicon Mac with Xcode's command-line tools, Python 3.12, `sdl2`,
`pkg-config` and `capstone` from Homebrew, and prepared inputs (see PLAN.md, step 2).

```sh
cp local.env.example local.env    # then fill in the paths
./build.sh                        # the first build takes 10 to 20 minutes, later ones seconds
./run.sh                          # offline, 60 seconds; stops at the game's offline message
./run.sh --online                 # sign in and play
./run.sh --logout                 # forget the saved sign-in
```

Each run gets its own folder in `$RSPLUS_WORK/runs`, with the log in `native.log`. The
game runs in a sandbox: it writes only there, cannot read the home folder, and reaches
only Ubisoft's servers. `--reuse-run FOLDER` starts with the settings and downloads of an
earlier run.

| Variable | Meaning |
|---|---|
| `PC_AUDIO_INPUT`, `PC_AUDIO_OUTPUT` | Part of a device name. Default input: a USB interface before the built-in microphone |
| `PC_AUDIO_CHANNEL` | Input channel, from 1. Default 1 (5 on an HX Stomp) |
| `PC_AUDIO_BUFFER` | Device buffer in frames, default 128 |
| `PC_AUDIO_METER=1`, `PC_AUDIO_MUTE=1` | Log levels and dropouts; play nothing |
| `PC_FRAMES=1` | Frame counts. `2` also saves pictures, but waits for the GPU: not for timing |
| `PC_VMPROF=1` | Time spent in the emulator, and `vmprof.txt` with every address |
| `PC_NO_RESUME=1` | Turn off re-entry at return sites, for comparison |
| `PC_STARTUP_TRACE=1`, `PC_NETTRACE=1` | Sign-in states; socket calls (never their data) |

## How it works

| Folder | What it does |
|---|---|
| `recomp/` | Turns the unpacked game into arm64: `imports.py` (which Windows call each stub makes), `shards.py` (corrects and compiles the lifted code), `extra.py` (lifts functions the first lift missed), `runtime.py` (adapts the recompiler's runtime), `build.py` (links it all) |
| `native/` | The Mac side: dispatcher and emulator fallback (`pc_dispatch.inc`), Windows core (`pc_core.c`), window (`pc_ui.*`), network and session (`pc_net.c`), audio (`pc_audio.c`), microphone permission (`pc_mic.m`) |
| `login/` | Ubisoft sign-in: `web.py`, the small windows, and the Keychain helper (`vault.m`) |
| `app/` | `launch.py` (sandbox, sign-in, run folder) and `gateway.py` (only Ubisoft's hosts) |
| `tests/` | `audio_test.sh` runs the audio code against this Mac's devices, silently. `test_login.py` runs the sign-in logic without network |
| `third_party/` | The recompiler, [x64-mac-recomp](https://github.com/Zertrox123/x64-mac-recomp) (MIT), with our fixes |

Code that is not lifted (the copy protection's own virtual machine, and anything missed)
runs in the Unicorn emulator. [docs/findings.md](docs/findings.md) has the facts learned
on the way: addresses, dead ends and why things are the way they are.

## Progress log

- **2026-12-27:** Split off from the iPad port's repository. Wine and Ubisoft Connect left behind.
  - 1,303 functions that ran in the emulator are now native, and functions can be re-entered
    after a call. Emulated game code in a 30-second offline run: from 5.4 s to under 0.01 s.
  - Checked from this folder: build, offline run up to the game's offline message, audio
    test, sign-in logic against made-up answers. Not checked: a real sign-in and the menu.
