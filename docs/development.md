# Building it and how it works

For players, see the [README](../README.md). What is next is in [PLAN.md](../PLAN.md).

The game's x86-64 code is recompiled ahead of time to arm64. The Windows, Direct3D and audio calls it makes are answered by our
own code on macOS. The repository holds only that code and the open-source recompiler. The game, anything made from it, keys and
logins never go in.

## Build and run

Needs an Apple Silicon Mac with Xcode's command-line tools, Python 3.12, `sdl2`,
`pkg-config` and `capstone` from Homebrew, and the game's Windows files from
Steam (depot 2834911).

```sh
cp local.env.example local.env    # then fill in the paths
./build.sh                        # the first build takes 10 to 20 minutes, later ones seconds
./build.sh workshop               # Rocksmith Workshop, the arrangement editor
./build.sh --app                  # only our own part, after a change in native/
./run.sh                          # offline, 60 seconds; stops at the game's offline message
./run.sh --online                 # sign in and play
./run.sh --online --fresh         # the same, with no settings or downloads from earlier
./run.sh --logout                 # forget the saved sign-in
```

Each run gets its own folder in `$RSPLUS_WORK/runs`, with the log in `native.log`. The
game runs in a sandbox: it writes only there, cannot read the home folder, and reaches
only Ubisoft's servers. Online, the game's settings and downloads are kept in
`$RSPLUS_WORK/player` from one start to the next. `--reuse-run FOLDER` starts with those of
an earlier run instead.

Rocksmith Workshop runs in a sandbox of its own: no internet, it can read only `.rsw`,
`.xml`, `.musicxml` and `.mxl` files in the home folder, and save only `.rsw` files outside its own. It keeps its settings in `$RSPLUS_WORK/player/workshop`.
`./run.sh --workshop` starts it alone, but it closes again when it finds no game to talk to (`RSPLUS_BESIDE`: the run folder of one).

| Variable | Meaning |
|---|---|
| `PC_AUDIO_INPUT`, `PC_AUDIO_OUTPUT` | Part of a device name. Default input: a USB interface before the built-in microphone |
| `PC_AUDIO_CHANNEL` | The input channel offered as the default, from 1. Default 1 (5 on an HX Stomp) |
| `PC_AUDIO_BUFFER` | How many frames the devices work with at a time: 32, 64 (default) or 128. The app's Sound delay |
| `PC_AUDIO_LINEUP=0` | Do not line the input up with the output |
| `PC_AUDIO_DRIFT` | For tests: the input's clock runs so many millionths fast (`tests/audio_test.sh --drift`) |
| `PC_AUDIO_CABLE=1` | For tests: the Mac's microphone again, as a pretend Rocksmith cable |
| `PC_AUDIO_METER=1`, `PC_AUDIO_MUTE=1` | Log levels and dropouts; play nothing |
| `PC_FRAMES=1` | Frame counts. `2` also saves pictures, but waits for the GPU: not for timing |
| `PC_SLOW=20` | One line for each frame over 20 ms: GPU time, waits, shader compiles. A summary every 10 seconds |
| `PC_GAPS=1` | One line the first time the program calls a Windows function that we answer only roughly |
| `PC_NET_LOGS=1` | Log what the game reports to Ubisoft about itself (`remotelog` and `events`), with IDs, names and codes masked |
| `PC_DRIVE=1` | Take mouse, key and screenshot commands from a file in the run folder, for tests (`native/pc_drive.m`) |
| `PC_SUBSCRIPTION=1` | The shape of Ubisoft's answers about the subscription: no IDs, names or dates |
| `PC_PAGE_TRACE=1` | How far a sign-in on Ubisoft's page got: its steps, error texts and checks for robots. Nothing that is typed, no tokens |
| `PC_STARTUP_TRACE=1`, `PC_NETTRACE=1` | Sign-in states; socket calls (never their data) |

## Test with a real account

Ubisoft may act against an account that uses modified software. So keep runs with one few and ordinary:

- Offline by default. Collect what needs the servers and check it in one start.
- One sign-in for a start, by the player, and stop at the first refusal. A sign-in elsewhere can end the session.
- No made-up notes on real songs: their results go to the account's statistics. Use the Workshop's Playtest.
- Buy, report and share nothing.
- End a run by quitting the game (Cmd+Q, or stopping `run.sh`), never by killing it.
- Do not disguise the client, and do not block or change what the game reports to Ubisoft.

## Make a release

Only the owner can do this: installed apps take an update only if it is signed with the owner's key.

1. Once: make the key, outside the repository, and keep a copy somewhere safe. If it is lost, installed apps can never be updated again. Whoever
   has it can put any program on the players' Macs.
   `openssl ecparam -name prime256v1 -genkey -noout -out FILE`
2. Once: add `RSPLUS_REPO=owner/name` and `RSPLUS_RELEASE_KEY=FILE` to `local.env`. Both end up in the app, the key only as its public half, so
   the app needs both to find its updates.
3. Play some kinds of songs and pages that are new to it, and merge the player's own `My Games/pipelines.txt` into `app/pipelines.txt`: the shader pairs
   and settings that the game draws with, so that a new player's Mac makes them while the game starts. It holds only checksums of the game's shaders and may be public.
4. Search the new commits for private data and game files before every push: paths of this Mac, private e-mail addresses, keys, tickets. What is pushed stays public.
5. Keep `RSPLUS_PARTS/own`: with another Keychain helper macOS asks the players for their password again.
6. Raise `VERSION` in `app/build_app.py`, run the tests, and then `python3 app/build_app.py --release`. It stops if a path of this Mac is in the app.
7. On GitHub, make a release with the tag `v` and the version (`v0.1.0`), without the "pre-release" mark: the app asks for the latest release, and
   GitHub leaves marked ones out of that. Attach the `.zip` and the `.zip.sig` from `$RSPLUS_WORK/dist`.
   Its text is what players see as "what is new".

The app is not notarised, because we have no Apple Developer ID. [install.md](install.md) says how players open it the first time; never tell them to
turn Gatekeeper off for the whole Mac.

Our own files have no licence, so ordinary copyright applies. The texts of the other projects' licences
have to stay, in the app and in `third_party/`. Only the updater talks to GitHub; the game reaches only Ubisoft's hosts.

## How it works

| Folder | What it does |
|---|---|
| `recomp/` | Turns the game into arm64: `unpack.py` (unpacks the exe), `imports.py` (which Windows call each stub makes), `lift.py` (finds the game's functions and turns them into C), `shards.py` (corrects and compiles that C), `regs.py` (keeps the game's registers in C variables, which makes it fast), `runtime.py` (adapts the recompiler's runtime), `build.py` (links it all). `versions/` has what must be known about each version of the game; `newversion.py` makes that file for a new one, converts it and starts it. `sdk/` is our own small set of system declarations, so that the converted code compiles without Apple's SDK |
| `native/` | The Mac side: dispatcher (`pc_dispatch.inc`), Windows core (`pc_core.c`), window (`pc_ui.*`, `pc_frame.m`), network and session (`pc_net.c`), audio (`pc_audio.c`), microphone permission (`pc_mic.m`), MIDI keyboards (`pc_midi.c`). For the Workshop: windows (`pc_window.m`), drawing and text (`pc_draw*.m`), file dialogs (`pc_dialog.m`) |
| `login/` | Ubisoft sign-in: `web.py`, the window with Ubisoft's own page (`websignin.m`), our own small windows for when that page does not work (`signin.m`, `twofa.m`), and the Keychain helper (`vault.m`) |
| `app/` | `launch.py` (sandbox, sign-in, run folder) and `gateway.py` (only Ubisoft's hosts and its picture store at Akamai). For players: the app's window (`main.m`), `steam.py` (has the player's Steam app download the game), `install.py` (that and the conversion), `journal.py` (the installation log), `update.m`; `build_app.py` puts that app together with [other projects' programs](parts.md) |
| `tests/` | `audio_test.sh` and `midi_test.sh` run the audio and MIDI code against this Mac's devices, silently. `time_test.sh` compares the date functions with the Mac's calendar. `net_test.sh` tries what the log shows of an account, with made-up data. `test_login.py` runs the sign-in logic without network, `test_websignin.py` the window for Ubisoft's page with a small page on this Mac, `test_launch.py` the sandbox and the log with a small program in the game's place. The other `test_*.py` check the steps of the conversion. `shard_diff.py` runs functions before and after `regs.py` on made-up states and compares them |
| `third_party/` | The recompiler, [x64-mac-recomp](https://github.com/Zertrox123/x64-mac-recomp) (MIT), with our fixes |

The result is two parts. `program.dylib` is the game, converted on the player's Mac from their own files. The app is only our
code, holds nothing of the game, and loads that library when it starts (`native/pc_tables.h`).

`install.py` tells the window how far the whole installation is. `PARTS` in it says how long each part takes; correct it when a part gets much
faster or slower. Everything on its stderr, and all that `build.py` prints, goes in `install.log` in the player's folder. A new start adds to that file, until
it is over 4 MB, or if a version before 0.1.1 wrote it. Players may publish it: nothing of an account and no line of the converted code may go in.
A program that `install.py` starts must not write there itself, because its words would keep the player's name: use `journal.run`. `play.log` has
what `launch.py` says and the last 200 lines of the game's `native.log`, under the same rules.

Nothing is emulated. The copy protection's own code is not converted: what the game needs of
it is replaced, the rest is skipped. [findings.md](findings.md) has the facts learned
on the way: addresses, dead ends and why things are the way they are.
[progress.md](progress.md) says what each version brought.
