# Plan

Goal: an installer that fetches the Windows game from the player's own Steam account,
recompiles it on their Mac, and leaves a working online app with its own Ubisoft sign-in.
The player installs nothing else.

Do step 1 first: everything online depends on it. Steps 2 and 3 can then go in parallel.

## 1. Sign in without Ubisoft Connect, all the way to the menu

Every menu run so far used a session read out of the Windows game in Wine. `login/web.py`
gets one straight from Ubisoft, under another Ubisoft app's ID because the game's own ID
is refused. The open question is whether the game's services accept that session.

- Run `./run.sh --online`. **Only the player signs in.** Done when the Home menu appears
  with the right profile name.
- Then: a two-step code, save the login, sign in with it, `--logout`.
- A session lasts a few hours. Renew it while the game runs.
- If the services refuse the session, stop and report it. Do not disguise the client or
  fake an account or subscription answer.
- Only one session per account works at a time. A sign-in elsewhere can end this one.

Fallback for comparison: the old repository's `--connect` still works.

## 2. Build from the Steam files alone

Today's build starts from inputs that were made by hand and cannot be shipped. Each needs
a replacement that runs on the player's Mac:

| Input today | Where it came from | Needed |
|---|---|---|
| The game's files | Steam depot 2834911, by hand | Download with the player's own Steam login (app 2834910); check the version |
| `unpacked.exe` | Memory of the game running in a Windows VM | The exe on disk is packed. Unpack it without Windows. Idea: run only its unpacking stage in our emulator; it finishes before the game's own start |
| `game.img`, `pc_regions.bin` | A full memory dump of the game after start-up, taken in that VM | Start from a clean image. The dump also carries another machine's state, so it must never ship |
| `dlls/` (27 files) | That Windows VM. Most are Microsoft's and cannot be redistributed | Find what still reads them now that the protector's loader is skipped; replace that with small tables of our own |
| Lifted code | A chain of one-off builds with roots from Ghidra | One step from image to code. `recomp/extra.py` shows that pointers and `lea` targets find what the unwind table misses |
| `sdfkey.txt` | **The iPad app's binary** | Get it from the PC game. The two strings are encrypted in the image at `0x70035b1890` and `0x70035b18b8` |
| Addresses in `native/` | This exact version of the game | Refuse other versions clearly at first; later find them by pattern |

Start with the DLLs and the clean image: they show whether a build can start without the
memory dump. The unpacking is the biggest unknown.

## 3. Play a song

- Listen to the menu music. Every run so far was muted.
- Choose the guitar input in the game, tune, play a song, pause, see the results, return.
- Measure round-trip latency. Unplug and reconnect the interface.
- Profile a song with `PC_VMPROF=1`. What still runs in the emulator there is next to lift.

## 4. The installer app

- One app: get the game, build, sign in, play. It must show progress and resume.
- Building needs a C compiler. Requiring Xcode's tools breaks "installs nothing else", so
  decide between bundling a compiler and emitting arm64 directly.
- Check every licence before shipping. Unicorn is GPL-2.0.
- Repair the app when Steam updates the game.

## Smaller things

- `native/pc_net.c` still has the old email sign-in through the game's own code
  (`PC_SIGNIN_FD`) and experiments (`PC_FAKECONN`, `PC_NOPROXY`, `PC_PROBE`). Remove them once step 1 works.
- Newer x64-mac-recomp releases fix inline jump tables and some 64-bit MMX instructions.
- With the newest graphics files the Home menu has not been looked at.
