# Progress log

Newest first. Only what changes the picture: what now works, what failed and why, and what
was not tested. Lasting facts go in [findings.md](findings.md), next steps in [PLAN.md](../PLAN.md).

## Version 0.1.2

- Ubisoft's own page to sign in, described below.
- **A game that hangs when it is told to quit** is ended after 15 seconds. The owner pressed Cmd+Q within about half a minute of a signed-in start of 0.1.1: the
  game's main thread then waited in a loop of its own shutdown (`fn_7000f9a6c0`), all other threads slept, and only Force Quit helped. What it waits for is not
  known. Offline it does not happen: asked to quit after 0.5 to 12 seconds, the game ended within 2. The limit is tried with a small program that never ends, not
  with the game.
- The game built in this folder had no icon in the Dock: macOS remembered the app from before it had one. The build now changes the app's date, and the icon is there.
  The installed app was not affected.
- **Version 0.1.2 as a zip, signed with the owner's key**: unpacked, and its installer run from a script on a copy of a finished 0.1.1 installation. That took 23
  seconds. The game then started offline and quit, Ubisoft's page opened from the packed app, and the app was still as signed.
- Not tested: a signed-in start with this version, the update from the window of 0.1.1, and an installation from nothing.

## Ubisoft's own page to sign in

- Without a saved login, Play opens Ubisoft's own page in a window of ours: for an e-mail address, Steam, PlayStation, Xbox, Facebook and Twitch, and to create an
  account. **Page not working?** under it opens our own window for an e-mail address and password, which was the first one before. The session that the page gets goes the same way as one from a password.
- **Tried with the real account:** e-mail and password on that page. Ubisoft's robot check stopped the first click, the second went through, and the game's server
  accepted the session. **PlayStation and Facebook accounts work too**, with a two-step code by e-mail on the page, into the game. Steam's window opened, took the sign-in and
  closed, and Ubisoft then refused it because that account is not linked. The window now says to click again after the check; that line is tried only with a made-up event.
- Tried without an account: Ubisoft's real page opens in the window with the five buttons, and Steam's sign-in form opened from it in an earlier trial program. The rest with a small
  page on this Mac and made-up sessions (`test_websignin.py`, `test_login.py`).
- **Saving the login works** after Facebook: the next start signed in with one click, without Facebook or a code.
- The sign-ins above were made when our own window still came first. The new order is tried only with made-up data.
- Not tested: Steam with a linked account, Xbox, Twitch, and creating an account there.

## Version 0.1.1

- The installer's window and log, and the 18 faults below.
- **Version 0.1.1 as a zip, signed with the owner's key**: unpacked and installed into an empty folder with an "ä" in its name, with this repository and Homebrew
  blocked and `/usr/bin:/bin` as the path. The conversion took 15 minutes. Both programs then started offline and quit, and the app was still as signed. The
  Steam step was left out, and the installer was started from a script, not from its window.
- That found one more fault: the Workshop did not start from such a folder, because our Windows functions read a file's name in the default encoding as if it
  were not UTF-8. Fixed.
- Not tested: a signed-in start with this version, and the update from the window of 0.1.0.

## 18 faults from a review of the whole code

- **Installer and logs:** a chosen folder may have letters like ä in its path. Try Again asks only for the room that is still missing. A full disk is
  reported as such. The player's name stays out of `install.log` when a copy fails, and a log that 0.1.0 wrote is replaced. `play.log` now has the
  launcher's lines and the end of the game's log. Sign Out says when it fails.
- **Game and Workshop:** float-to-integer conversions give what x86 gives for huge, infinite and NaN values. A function with an exception handler keeps it
  while its rest runs after a call that returns elsewhere. `ExitProcess` ends the program from any thread. The input is opened again when its sample rate
  changes. An expired session is no longer handed out. All displays are reported. Account IDs and IP addresses are masked in the network log.
- **Build:** a change to any runtime header compiles again, and a second game update cannot write an empty list of exceptions.
- Tried: the game and the Workshop converted anew (12 and 3 minutes) and all tests pass. Offline and muted, the game reaches its offline message and quits. The
  Workshop starts and closes because no game answers it, as before.
- `shard_diff.py` finds no difference in its 400 functions. Among 1,500, one (`fn_70003b6db0`) stores NaN in place of 0 for 1 of its 51 made-up states. The
  scripts before this change do the same. The cause is a signalling NaN in the made-up data, which the compiler treats in another way than x86: see
  [findings.md](findings.md). Left as it is.
- Not tested: a sample rate that changes on a real device, a second display, a session that expires, an exception inside such a rest of a function,
  `ExitProcess` on another thread, the new alert for Sign Out, a signed-in start, and the Workshop beyond its start.

## The installer says what it does, and keeps a log

- The bar now shows the whole installation, with the step, the part and a percentage under it. **Show Details** shows the log as it grows. In 0.1.0 the
  bar only swept back and forth on macOS 27, whatever the installer said, and `install.log` stayed empty unless something failed.
- The log has the Mac, macOS, the disk, memory, Apple's tools, Steam's answers, every step with its time, and all of a fault. A new try adds to
  it. The home folder's name is left out, and so are the lines of code in the compiler's messages.
- Tried in the window with this version's scripts on a copy of a finished installation, with 9 compiled parts taken away: 2 minutes 17 seconds, and both
  programs came out byte for byte as before. That is also what a player of 0.1.0 waits for this update. A compile error made on purpose is in the log.
- Not tested: a whole installation from nothing with it, a download from the real Steam, and the packed app's own window.

## Version 0.1.0, the first release: a beta

The code and the release are on GitHub since 28 December 2026. It is called a beta in its title and text, not with GitHub's "pre-release" mark: the app asks
for the latest release, and GitHub leaves marked ones out of that, so no player would be offered the update.

## Checks before the first release

- **Private data**: none in the files or in any commit. The packed app did have some: the two programs' debug records named this Mac's folders. They are
  taken out now, and packing stops if such a path is in the app. The app without them starts offline and quits.
- **From a fresh copy** of the repository, with an empty work folder and only the Steam files: the game and the Workshop build, start offline and
  quit. The converted parts have the same sizes as here. This Mac has Homebrew and the tools for developing, so it does not stand for a player's Mac.
- **Version 0.1.0 as a zip, signed with the owner's key**: unpacked and installed with Homebrew, this repository and earlier builds blocked, an empty
  home folder and `/usr/bin:/bin` as the path. The conversion took 18 minutes. Both programs then started offline and quit, and the app was still as signed.
  The Steam step was left out: the game's files were put in place first. The installer was started from a script, not from its window.
- Not tested: installing under a new macOS account, a signed-in start with this app, macOS's question at the first start of a download, and an update from GitHub.

## Quitting, and what the game reports

- **Cmd+Q in the game** did nothing, and stopping `run.sh` killed the game. Both now end it properly in about 2 seconds, offline; Cmd+Q also after a
  signed-in session. One function that runs only at the end was missing from the conversion.
- **Cmd+Q in the Workshop** works, and leaves the song file alone when nothing was changed. During a playtest it closed the Workshop behind a dialog and
  the game crashed, twice; now nothing happens until the playtest is ended. With unsaved changes it asks whether to save.
  Not tested: the dialog's own "Stop playtest" button, which did not react to simulated clicks.
- **The game's own logs to Ubisoft** (`PC_NET_LOGS=1`) name no fault of ours: requests that went well, the start, pages opened, time played.
- The highway at 1470 x 956 is drawn correctly in Playtest, at 61 frames a second.

## Full resolution, two clocks, and playing during an update

- **Frame rate** at 2940 x 1912 with 4x anti-aliasing on an M2: the highway now runs at a steady 60. The GPU needs about 7.3 ms a frame instead
  of 14.1. Looked at: menus, settings, changing the resolution, the highway in the Workshop's Playtest. The Workshop with the same change draws as before. A song started in the game itself was
  not tried with it, because the game wants to measure a guitar's noise first.
- **Two devices with clocks of their own** (a USB cable and the Mac's speakers): the input is now read a little faster or slower to
  follow the output's clock. It costs 0.17 ms, and only then: one interface for both works as before. With a clock made to run 300 millionths
  fast, the input lost and repeated buffers before (384 frames in 12 seconds) and none in the last 20 seconds of a run now. It also followed a
  virtual device. While the Mac was busy with other things, buffers were lost with and without this. Not tried with a real interface.
- **An update** no longer keeps the player from playing: the app sets the version before aside, and "Play the Old Version" starts it while
  the new one is converted. The conversion stops for that time and goes on afterwards. Tried in the packed app with a pretend update and the game
  offline, not with a release from GitHub.
- **On the account**, each undone again: saving a song, another instrument look, another default tone, another tone in a slot. All kept
  after leaving the page.
- The licences of everything in the app are checked and their texts are in it. Our own files get no licence.

## The menus and the Workshop, looked through

Everything that needs no guitar was opened once with the subscribed account. Nothing was saved or changed, except that opening one
introduction video marked it as seen.

- Right as they are: the learning path guide, the Basics path, a lesson video with sound and subtitles, the song lists of the Play page, tones with
  their pedals, nameplates, daily and onboarding challenges. In the Workshop: the menus, all side panels, the mixer, the scratch
  track, the tone library that comes from the game, the open window.
- Fixed: the challenges said "Reset: 0h 0m", because Windows' `SystemTimeToFileTime` always answered 1970. It now counts down to
  midnight. The Home page gives its weekly reset in UTC and the daily one here follows the Mac's time zone; not compared with Windows.
- Fixed: scrolling with a trackpad. Slow scrolling did nothing in the game. Now 40 points move one row, as in the Workshop. Tried with
  made-up trackpad events, not with fingers.
- Fixed: after a dialog in the Workshop the page stayed dark until the mouse moved.
- In the Workshop, Esc closes dialogs but not menus and drop-down lists. The key arrives, so it seems to be the program's own way; not compared
  with Windows.
- Not tried, because it changes the account or the song: making and changing song lists, saving tones, other instrument looks, sharing from the Workshop,
  importing files.

## A shorter delay from guitar to sound

Clicks in place of the guitar, timed on their way through the game at Home (`ping`), in milliseconds from the input device's hardware to the
output's. What the devices add themselves is not in it: the Mac's own microphone and speakers report about 30 and 23 more, a good interface 2 or so.

| | Input | Game | Output | Total |
|---|---|---|---|---|
| Before, the game's buffer setting at 4 (its default here) | 3.7 | 24.2 | 6.8 | 34.8 |
| Before, at 2 | 3.7 | 17.8 | 6.8 | 28.4, and 30 to 31 in other starts |
| "Short" (64 frames), at 2 | 3.7 | 18.6 | 5.5 | 27.8 |
| "Shortest" (32 frames), at 2 | 3.7 | 17.8 | 4.2 | 25.8 |

- The game's own Audio Engine Buffer Size works; 2 is the smallest its slider offers. Each step is about 3 ms.
- The game is asked for sound just before it is needed, not a whole buffer ahead, and the input is lined up with that by itself. So every start gives
  the same delay. If the game answers too late, it is asked earlier from then on.
- The installer app has a choice, Sound delay, that is used from the game's next start. "Short" unless the player changes it.
- No dropouts in the menus, also while pages load. **Not tested:** whole songs, a real interface, whether notes are still judged at the right
  moment, two devices with clocks of their own, and the same measurement on Windows.

## The subscription counts, the Workshop works with the game, and the picture matches Windows

- With the subscribed account, three paid songs played, one from start to the results page without a sound dropout. Riff
  Repeater, the practice presets and the tablature views work. The results of the songs come from the noise of a room: nobody played.
- The Workshop opens from the game's settings, finds the game and plays the demo song through it. Waveform, notes and saving
  work. Its own drawing effects are now run as they are, not imitated.
- What we had only approximated was compared with Windows and corrected in the game: anti-aliasing (it was always off; the game now picks 4x),
  video memory, the list of resolutions, texture filters, the keyboard by the player's layout, time zones, language and region, the game's own mouse pointer.
- The game no longer waits for the graphics card in every frame (8 to 10 ms each). In a song at 1470 x 956 with 4x anti-aliasing the
  picture kept up to 112 frames a second before that change, 60 with the screen's rate, and the processor use was 72 % of one core.
- A first start with nothing cached: all shaders were ready after about 12 seconds, before the menu. A song played then had one late
  frame, and two came while it loaded. So the installer needs no step for shaders.
- The game and the Workshop have icons, and the installed app says how to start them later.
- Display settings: a new resolution used to hang the game and "Window" to crash it. Window, Borderless Window, Fullscreen and
  2940 x 1912 now work. At 2940 x 1912 with 4x anti-aliasing a song ran at 50 to 54 frames a second on an M2: the graphics card is the limit.
- Behind another window the game drew about 119 frames a second for nobody. It now keeps to the screen's rate there too.
- Search, Play, Learn and Customize open. Play used to end in error DRUM-01 ("no internet"), because one of its pictures comes from Akamai,
  which the gateway refused. That one host is now allowed.
- Not tested: exercises and chord charts (the game first wants to measure the guitar's noise, which needs a guitar), bass, other languages than the Mac's own, starting the Workshop from an installed app.

## Apple's compiler instead of our own, and no shop

- **Smaller installer:** 47 MB on the disk (was 403) and a 15 MB download (was 131). The compiler is no longer in it: players
  install Apple's free Command Line Tools, and the installer helps them (`app/compiler.py`). A conversion from nothing with only
  those tools and the app's own Python took 18 minutes for the game and the Workshop, and both start offline. Tried with Apple's
  clang 21 only; the oldest one allowed is 15. The step for a Mac without the tools was seen in the window, but Apple's own
  installation was not run, because this Mac has them.
- **Buying:** on Windows it happens in Ubisoft Connect's overlay. Those calls used to get the answer "OK" and nothing happened; now
  they fail, and the game shows a message that sends the player to the phone app. Its button opens Ubisoft's page in the browser. The
  message was shown by a test command only. **Not working in the game when last tried:** "Get Premium" led to an empty page that
  Escape did not leave, and the message did not come. It has to be tried again with an account without a subscription.
- **Docs:** the README is for players, `docs/development.md` for the rest.

## An installer app, window controls, and the game in two parts

- **Two parts:** the app is only our code (about 1 MB each for the game and the Workshop); the converted game is a library made
  on the player's Mac, compiled without Apple's SDK. The two halves together start offline as before. **Not yet played signed in.**
- **Installer:** one app of about 400 MB with its own compiler, linker and Python. With only those, and nothing from Xcode or
  Homebrew, it converted the game and the Workshop in 19 minutes, and both start from there. Its window was drawn in all its
  states, but the whole way through it, from Install to a song, has not been clicked through.
- **Steam:** the player's own Steam downloads the game when the app asks it to. A full download of 1.33.0 took under 5 minutes
  and its files are the same as those we had. Steam missing, signed out, without the game or stalled: tested only with a
  stand-in for Steam.
- **Window:** resizing and full screen for the game and the Workshop. The game's picture is scaled, the Workshop redraws. The
  mouse hits the right spot at every size tried.
- **Updates:** signature and version checks pass their tests. No real update from GitHub, because there is no release.
- **Another build of the game:** `newversion.py` found all 21 places we depend on, the data key and all 6,152 calls to Windows in
  the build that Ubisoft Connect installs, whose copy protection is laid out differently.
  It converts and starts, up to the message that there is no connection. No file of that build is needed for anything else.
- **Two faults found that way:** the odd byte that the protector adds to a call to Windows can come before it or after it, and
  the converter lost cases of a switch when a function is entered in its middle. The second was in Steam's build too: 20 places
  where the game would have stopped. No crash we have seen is known to come from it.

## Rocksmith Workshop starts, and the game is rebuilt

- The Workshop is converted (114,312 functions) and runs: start page, welcome tour, menus and the open window. It draws
  sharply on a Retina screen. Its Windows drawing, text, windows and file dialogs are our own code.
- Alone it cannot open a song: the sound comes from the running game. The game opens it only with a subscription (a free
  account gets the offer to subscribe), so **the two have not been tried together**.
- Its sandbox was checked: `.rsw` files can be read and saved, other files in the home folder not, no internet, and the
  game's own files cannot be changed.
- The game built from the same code: 9 of 10 offline starts. The first one after the build was still loading when the test
  gave up at 13 seconds; the others took about 5. Signed in, a free song with a made-up signal: 59.6 to 60 frames a second,
  59 to 75% of one core, no dropouts, result shown. **Not played with a real guitar or the JBL yet.**

## No emulator, and the cable, a bass and a MIDI keyboard work in the game

- Unicorn is gone from the app and the build. All 19 functions that still needed it are converted. Offline starts take
  about 4 seconds, and signed-in runs reached none of the unconverted places.
- **Rocksmith cable**, as a Loopback device of that name: the game says "connected with a Real Tone Cable", hears the
  string and finishes its noise reduction. Not tried with a real one.
- **Bass**, a made-up signal through that cable: four strings tuned, part of a free song played, notes counted, results shown.
- **MIDI keyboard**, a virtual one: found at start and when plugged in while the game runs, keys and range recognised,
  notes counted in a song, results shown. The game needed Windows' notice that a device came or left.
- Changing JBL inputs by hand works, and so does going from the JBL to the cable. From the cable to the JBL the game says
  "Connection timed out" until the cable is unplugged and the page opened again. It gives up before it calls any of our
  sound code, so this looks like its own rule. Not compared with Windows.
- Only a few notes of each song were played, on the free account.

## The game is converted from the Steam files in one step, and plays

- `recomp/lift.py` turns the unpacked program into C by itself: 260,845 functions in about 80 seconds. Nothing of an
  earlier project's conversion is used any more. A full build takes 8 to 20 minutes on this Mac, a repeat 15 seconds.
- All 136,124 functions in the game's own table are read whole, checked against its bytes, and all but one are converted.
- Two mistakes in it crashed the game at start and are fixed, each with a test: bytes of the number 0.1 taken for
  padding, and functions cut at places that only tables of numbers pointed to.
- Five of five offline starts. Signed in: menu, the free song "Amazing Grace" at 59.6 frames a second, no sound
  dropouts, about 90% of one core.
- The tuner and the song were played with a made-up string (`play` in `native/pc_drive.m`): all six strings tuned, and a
  note in the song counted as a hit, with its effects. No frame waited for a shader.
- Not tested: a song to its end, a paid song, a real cable.

## Played with a guitar, and the one stall fixed

- The player played this build with a guitar: "works", with one stall. The log shows 368 ms, of which 352
  went to four shaders compiled as they were first drawn. No dropout in the sound.
- Shaders now compile in the background from the moment the game creates them. In a signed-in run with no
  shader remembered by macOS, no frame of the song waited for one. The first use of an effect still costs
  10 to 25 ms for its pipeline, a frame or two. Loading screens can still wait for shaders.
- The player then saw no stall in about a minute, but the guitar input was silent in that log. So the effects that
  only a played note shows are not yet tested with the new code; nor are the delay and a whole song.

## The Windows functions are named from the Steam exe alone

- `recomp/imports.py` now reads the names, scrambled, and the table of calls from the unpacked exe, and
  follows each stub itself. No Windows DLL, no other computer's memory, no Unicorn. About a second.
- All 6,151 calls known before come out the same, and one more. Three functions of `version.dll` had
  carried wrong names, and two had none.
- Checked: offline starts, and signed in through the menus into a free song: 60 frames a second, 82 to 88% of
  a core, no audio gap.
- Seen once, not looked into: opening a paid song from Home and pressing where Play is left an empty screen
  with music, and Escape did not leave it. No INTONE-01 message came.

## The game runs light, and gets its data key from the Steam exe

- A song now takes 71 to 90% of one processor core, measured for 24 seconds; before, 312 to 485%.
  60 frames a second, 2 of about 1,800 frames late (over 20 ms), no gap or overload in the sound.
  The gain comes from keeping registers in local variables and from new code for waits.
- The new waits first hung every start. The cause was the handles' numbers, not the waits: see findings.
- The player played a song on the guitar with the build before this one: notes were detected, the
  sound was good, but there was crackling, stutter and some delay.
- `recomp/datakey.py` finds the key of the data archive in the player's own exe. The file made from the
  iPad app is no longer used.
- Checked: 5 offline starts, one signed-in run, the sign-in, data key, audio and conversion tests.
- The player tried this build: "plays well". The log shows about 40 seconds of the song, with no dropout,
  but almost no signal on the guitar input.

## A free song plays, and the game remembers the guitar input

- A free song loads, scrolls, sounds and can be paused, resumed, restarted and
  ended, which shows the results. About 60 frames a second, no audio dropouts in the log. The game pauses by itself when nobody plays.
- The song's picture was wrong: bright purple fog, no particle effects, grey strings. Two causes:
  particle positions were lost, so every particle was drawn in one spot, and objects got each
  other's colours. Compared with recorded gameplay from 2022 and 2024, it now looks the same.
- Any input channel can be chosen in the game: input 3 of a JBL BandBox Trio, with the guitar
  heard through the game. The game now keeps its settings, so the input reconnects by itself at
  the next start.
- Not tested: a whole song played on the guitar, so no hit notes or score; latency; unplugging the interface.

## The game starts from the packed exe that Steam delivers

- `recomp/unpack.py` unpacks it in seconds, without Windows and without running the protector.
  The code is byte for byte the same as in the memory dump. The build now uses this image.
- One more protected function is skipped, which saves 6 seconds of emulation at start-up.
- Checked offline and online. The lifted code and the names of
  the Windows calls still come from the earlier, hand-made inputs.

## No Windows DLLs and no memory dump at run time

- The app no longer contains or reads the 27 Windows DLLs or the 46 MB of another machine's
  memory. Small records of our own stand in for them. An offline run gives the same log and
  reaches the same message as before. Online it reaches the menu and plays a song.
- `SendMessage` had been running captured Windows code in the emulator. It is now our own and
  runs on the window's thread; a message from another thread waits 0.016 ms on average.
- Every channel of an audio interface is offered to the game as its own input. Online, settings
  and downloads are kept between starts. The game's request to extend its session is let
  through. The audio tests pass.

## Home menu with our own sign-in

- Signed in with the saved login, traded that session for one under the game's own ID, and
  reached the Home menu. The player confirmed the profile name. No Wine, no Ubisoft Connect.
- 590 requests, one refused: the list of new videos (400, error 210003).
- The sign-in windows no longer cut off text, and their buttons are on the right.
- A password sign-in gets there too (seen in the log and the drawing, not confirmed by eye).
  `--logout` forgets the login on this Mac; Ubisoft offers no way we know to cancel its token.
  Closing the terminal stops the game.
- Not tested: a two-step code, and a session running out.

## First sign-in of our own: refused by the game's server

- Ubisoft accepted the password sign-in, and its common services accepted the session. The
  game's own server did not: `/v1/session/id` on `public-api-retail.ib.ubi.com` answered 401,
  error 203001, twice in one run. The game showed its connection message, not the menu. With a
  session from Ubisoft Connect the same request got 200.
- The sign-in now passes on only what Ubisoft answered, never follows a redirect, and says so
  when the Keychain or Ubisoft refuses. The log names the request each status belongs to.

## Fewer functions in the emulator

- 1,303 functions that ran in the emulator are now native, and functions can be re-entered
  after a call. Emulated game code in a 30-second offline run: from 5.4 s to under 0.01 s.
- Checked: build, offline run up to the game's offline message, audio test.
