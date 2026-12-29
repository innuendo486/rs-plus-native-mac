# Plan

What is left to do. What works already is in the [README](README.md), and what each version brought in [docs/progress.md](docs/progress.md).

## Installing and updating

- A clean install under a new macOS account, and on macOS 14.4 and 15 with the older Command Line Tools (clang 15 is the oldest allowed).
- Whether macOS asks for the microphone again after an update.
- When Steam updates the game: run `recomp/newversion.py`. Not known: whether Ubisoft still accepts an older version then. A changed copy
  protection needs work by hand.

## Playing

- Exercises and lessons with notes.
- Unplugging an audio interface and plugging it in again.
- "Get Premium" without a subscription showed an empty page with no way back. Our message that nothing can be bought here should come.
- A paid song without a subscription once left an empty screen with music.

## Delay from guitar to sound

- A whole song with the Rocksmith cable and the Mac's speakers, which have clocks of their own.
- "Shortest" as the normal choice. It has no dropouts with an audio interface so far; a Mac that is busy with other things is still to be tried.

## Signing in

- Steam, Xbox and Twitch with an account that is linked already, and creating an account on the page.
- A new Ubisoft account that was never used with Rocksmith+ on a PC.
- A two-step code in our own window. If Ubisoft's page keeps working, take our window out.
- A session that expires in a long run.

## Rocksmith Workshop

- Importing a song, the open and save windows, the clipboard, drag and drop, sharing.
- "Stop playtest" in the dialog that locks the window during a playtest.

## Smaller things

- Game pads, the system's input level, and text input for Asian languages are missing. `PC_GAPS=1` and `[gap]` lines in the log show more.
- Other languages than the Mac's own, an interface that changes its sample rate.
- Why the game can hang when it is told to quit soon after signing in. It is ended after 15 seconds now.
- Saved settings in Ubisoft's cloud.
- Newer x64-mac-recomp releases fix inline jump tables and some 64-bit MMX instructions.
