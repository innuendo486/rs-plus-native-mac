# Plan

Goal: an installer that fetches the Windows game from the player's own Steam account,
recompiles it on their Mac, and leaves a working online app with its own Ubisoft sign-in.
The player needs Steam and Apple's Command Line Tools, and installs nothing else.

Order now: the rest of step 6, then step 7, then what is left of step 4 before the first release.

## 1. Sign in without Ubisoft Connect, all the way to the menu

`login/web.py` signs in under another Ubisoft app's ID, because the game's own ID refuses a
password, and then trades that session for one under the game's ID. The game's own server
accepts the result. Without the trade it answers 401.

**Done: the Home menu appears with the right profile name.** What is left:

- **Only the player signs in.**
- A two-step code is not tried for real.
- A session lasts a few hours. The game extends it itself, and that request now goes through.
  Check it with a long run.
- If the services refuse the session, stop and report it. Do not disguise the client or
  fake an account or subscription answer.
- Only one session per account works at a time. A sign-in elsewhere can end this one.

## 2. Build from the Steam files alone

The build needs only the game's Windows files, which the player's Steam downloads (`app/steam.py`).

**Done: `recomp/unpack.py` makes the program's image from the packed exe in seconds, without
running it, and the game starts from it.** `datakey.py` finds the key of the data archive there too, and
`imports.py` which Windows function each call means. `lift.py` turns the game's code into C in one step.
No DLL file, memory dump or earlier build is used.

## 3. Play a song

**Done: a free song plays with the right picture and sound, any input channel can be chosen, and
the game reconnects it at start.** What is left:

- Tune and play a whole song with a guitar; check that hit notes count.
- Unplug and reconnect the interface.

## 4. The installer app

**Written:** one app that has the player's Steam download the game, converts it with Apple's Command Line Tools, and then starts it
(`app/main.m`, `app/install.py`, `app/compiler.py`, `app/build_app.py`), and its updater (`app/update.m`). What is left:

- Install and play from the app: the first sign-in, the microphone question, quitting.
- A clean install under a new macOS account, and on a Mac with macOS 14.4 or 15, which have older tools from Apple. Best on a
  Mac that never had them, to see Apple's own window: a new account still has the tools of the Mac.
- Try a Ubisoft account that was just made, once in the phone app and once on the website, and never used with Rocksmith+ on a PC. On Windows, Ubisoft Connect adds the
  game to the account; whether our sign-in works without that is not known.
- The licence texts of the libraries inside Python (`docs/parts.md`): one download. The other texts are in the app.
- The release key: made once by the owner and kept outside the repository. Then one update from GitHub for real.
- **No Apple Developer ID**, so the app is not notarised and macOS blocks its first start. `docs/install.md` is a draft of
  what the player does about it. Correct it from a real download on a clean account. Never tell players to turn Gatekeeper off for the whole Mac.
- macOS asks for the Keychain password again when the helper that reads the saved login changes, seen on 27 December. So
  releases reuse the same helper file (`app/build_app.py`). Keep `RSPLUS_PARTS/own` safe. Still to check: whether the
  microphone question comes back after an update.
- Licence: the owner wants nobody to modify the project, so "all rights reserved" with permission to
  read and run it. The exact text is not written yet. The recompiler in `third_party/` stays MIT.
- Check every other licence before shipping.
- Before the first push: search the files and the whole history for private data again. On 27 December 2026 neither the
  files nor the history had paths of this Mac, e-mail addresses, keys or tickets.
- **When Steam updates the game.** What we must know about a version is in `recomp/versions/`, and the app takes it from the
  converted library, so one app can run more than one version. For a new one, the owner runs `recomp/newversion.py`: it finds
  everything by comparing with the version before, converts, and starts the game up to its offline message.
  - Tried with Ubisoft Connect's build of 1.33.0, whose protector's sections are all different: it starts, with nothing done
    by hand. The game's own code was the same there, so a version with changed code is tried only with a made-up program and with this one's code moved.
  - The app asks Steam for the version it knows by its manifest, so new installs keep working after an update. Not known:
    whether Ubisoft's servers accept an older version then.
  - Left: when the new version has to be converted, the old one cannot be played until that is done. Keep both until then.
  - Not covered: a changed protector. That needs work by hand.
- The app updates itself from new releases on GitHub: it looks at start, shows what is new, and
  installs before the game starts, never during play. Tested with a server on this Mac only.
  - A release holds only our own code, never game files or code made from them. After an update the
    Mac rebuilds only the parts that changed, and keeps the old build until the new one works.
  - Check each download's signature before installing it, with a release key of our own: the public
    half is in the app, the private half never in the repository.
  - Only the updater talks to GitHub. The game itself still reaches only Ubisoft's hosts.
  - The GitHub repository exists and will be public (its owner, 2026-12-27). Push nothing before the check for private
    data and game files has passed, the licence text is approved, and the owner says go.

## 5. Rocksmith Workshop

`RSWorkshop.exe`, beside the game, is a program of its own: the editor for making arrangements. The installer should
install both. It is converted (`./build.sh workshop`), starts, and draws its start page, tour and menus.

**Works together with the game:** opened from the game's settings, it finds the game, plays the demo song through it, draws the
waveform, takes notes and saves. What is left:

- Its other menus, importing a song, and sharing (only looked at).
- Not tried by hand: clipboard, drag and drop, choosing a file in the open and save windows.

## 6. Test the whole game

With the subscribed account, once the player has signed in with it. Nothing is bought or changed on the account
beyond what playing does.

- **Paid songs**: the subscription is recognised and three songs play. Try other arrangements and a chord chart, with a guitar: the
  game may first ask to measure its noise, and that page cannot be left without doing so.
- **Without a subscription**: "Get Premium" led to an empty page with no way back, while the product IDs were empty texts.
  Try again with a free account; our message that nothing can be bought here should come, and the way back must work.
- **Bass**: works with a made-up signal. A real one is still to be tried.
- **Rocksmith cable** ("Rocksmith USB Guitar Adapter", USB 12BA:00FF): known by its USB ids or by its name.
  `PC_AUDIO_CABLE=1` makes a pretend one of the Mac's microphone, and a Loopback device of that name counts too;
  `tests/cable_play.c` plays notes into it. Works in the game that way, also unplugged and plugged in while it runs.
  A real cable is still to be tried by someone who has one.
- **Keyboard (MIDI)**: `native/pc_midi.c` works in the game with a virtual keyboard. A real one is still to be tried.
- **Online features.** Used so far, with good answers: sign-in, profile and level, catalogue and song downloads, album
  art, tones and the tone library, videos, lesson videos and their progress, challenges, nameplates, song results, play counts, statistics, news,
  notifications, search.
  Left, because they change the player's account: making and changing song lists, saving tones, instrument looks, the
  Workshop's sharing. The player tries these, or says that a test may. Lessons with notes need a guitar. Never tried: reporting a problem
  (do not send one), the store's pages (never buy).
- **Scrolling with a trackpad** in the game's lists: try with fingers whether 40 points for a row feels right (`native/pc_frame.m`).

- **Everything as on Windows.** `PC_GAPS=1` names each Windows function that we answer only roughly, and `[gap]` lines in the
  log name what the graphics leave out. Look at them after trying a new part of the game. Known and left: game pads, the input
  level set in the system, text input for Asian languages (the game turns it off).
- **Full resolution**: at 2940 x 1912 with 4x anti-aliasing a song runs at 50 to 54 frames a second on an M2, held back by the graphics
  card. See what 2x costs, and whether passes store or load more than they need.
- **Pipelines** (`native/pc_pipes.m`): the app brings a list of the shader pairs and settings the game draws with, so a new
  player's Mac makes them while the game starts, and nothing is compiled in the middle of a song. With nothing cached that took 12 seconds, so the installer needs no step for it. Before a release, play more
  kinds of songs and pages, and merge the player's own `My Games/pipelines.txt` into `app/pipelines.txt`. It holds the checksums
  of the game's shaders, nothing of their contents; it may be public (the owner, 28 December 2026).

## 7. The shortest delay from guitar to sound

The Windows version plays it safe. Core Audio should let us do much better: guitar in, through the game's tones, audio out.

Done: measured with `ping` (`native/pc_drive.m`), our part made smaller, and a choice in the installer app. 34.8 ms became 25.8 with the
game's own setting at its smallest, 2; see `docs/progress.md`. About 18 of that is inside the game.

1. **With a guitar and a real interface**: whole songs on "Shortest" without dropouts, and notes still judged at the right moment. The
   game subtracts the delay it is told, so if notes count as early or late, correct what `client_latency` reports.
2. **With a cable** from an interface's output to its input, to see what the devices really add.
3. **Two devices with clocks of their own** drift apart. The input is lined up again only while it is silent; in between a
   buffer is lost or repeated now and then, as on Windows. Changing the rate a little would avoid that.
4. **An interface not at 48 kHz**: see what the conversion adds.
5. "Shortest" as the normal choice, if it proves safe.

Compare the result with the Windows version on the same interface if someone can measure it there.

## Smaller things

- Newer x64-mac-recomp releases fix inline jump tables and some 64-bit MMX instructions.
- The save file is local. Ubisoft Connect also keeps it in Ubisoft's cloud.
