# Findings

Facts that were expensive to learn. Addresses are for Steam depot 2834911, manifest
`1431947728722367729`, as seen in the running build (the image starts at `0x7000000000`).

## Copy protection

- The exe on disk is packed with VMProtect. Its sections are plain LZMA streams inside `.vmp3`,
  listed in one table (at `0x66dcd2a` in this version). `unpack.py` unpacks them without running
  anything. The game's own sections come out the same as in a memory dump, except for addresses.
- The list of addresses to adjust and the import names are encrypted in the file. The addresses
  can be found by value; see `unpack.py`.
- We start at the game's real entry point, `0x7002b7c7d8`, and skip the protector's
  loader (`PC_SKIP_PROTECTOR=1`, set by the launcher). The road through that loader was a
  dead end.
- The protector replaced each call to a Windows function with a call to a stub.
  A stub reads a slot, adds the slot's key and jumps there. The table of slots, keys and names is in the
  image; the names use the same scramble as the strings, with another seed. `imports.py` reads it.
- `0x700663688c` decrypts strings and `0x70066368cd` frees them. We answer both. WinMain
  uses them for the key and IV of `sdf.sdftoc`; with empty ones the engine quits silently. Later code asks for 62 more
  (see "The subscription"). All are in the image, scrambled with one 32-bit seed; `datakey.py`
  works the seed out. The routine itself needs objects that the protector's loader makes.
- Two protected functions are long and their results are ignored:
  the archive checksum `0x700572e2fb` and part of the crash reporter `0x70064c5d45`.
  `skip_protected()` skips them.
- `0x70064c830f`, called from `0x70024b46ad`, decides whether to start a repeating check in a class
  with a scrambled name. When it still ran, it ended in a null jump, which counted
  as no. We skip it with the same answer. We take it for a tamper check; its code was not read.
- Nothing is emulated. Converted code goes to 11 places in the
  protector's sections: the four in `skip_protected()`, two string routines we replace, and five never seen to run
  in the current build (`0x70056f1360`, `0x700570f80a`, `0x7005727542`, `0x70064de976`, `0x70087679cb`). Those would
  answer 0 and leave an `[unconverted]` line in the log; look for it when something fails.
- A shift or a logic operation must clear AF. The recompiler left it stale, which broke
  the protector's arithmetic. Fixed in `third_party`.
- All imports go through the protector's stubs except two plain pointers, `SendMessageA` and
  `SendMessageW`, at `0x7002d17be0` and `0x7002d17be8`. The other Windows addresses in the image
  (from `0x700806b000`) are the protector's own import table.

## Recompiled code

- If a call returns somewhere other than the next instruction, the function gives up its C
  frame and the dispatcher takes over (`rt_diverged`). So every function can also be entered at each of its return
  sites (`pc_resume`). The user interface's script interpreter (`0x700026b600`) needs it most.
- The functions that are easy to miss are mostly small ones without an unwind record,
  reached only through a pointer. `lift.py` finds them.
- **Reading a whole block of code in one go goes wrong.** Jump tables lie between the functions, and read as
  code they "call" random addresses, which then cut real functions apart. `lift.py` reads each function
  of the exception table (136,865) on its own, and what lies between them separately.
- **A function's end is not where its code seems to end.** One without an unwind record that finishes in a switch was
  read on into the switch's table, and after a call that never returns the padding swallowed the next case. `lift.py`
  now finds the tables from the instructions that use them, and reads every case from its own start.
- The protector emptied the relocation table. Pointers to code have to be searched for in the data.
- **Registers in memory cost the most.** The lifted C kept every register and flag in `*c`, and the
  guest's memory accesses are acquire loads and release stores, so the compiler could keep nothing in
  a machine register across one. A hot audio function of 770 instructions became 3,418. `regs.py`
  holds them in local variables and copies them only at calls and returns: 1,027.
- A label that an exception or a jump table can reach ties every register to memory. Those rare
  entries go to a second, unconverted copy of the function.
- Thread-local variables cost a function call each on macOS, and the compiler fetches them at the top
  of a function even when only a rare branch uses them. Keep them out of `rt_call`.
- Native code that replaces a game function must name its address in `native/`. All other lifted
  functions are called by name and would not notice. The log says `is replaced but called by name`.
- **A signalling NaN in `minss` or `maxss` with a constant** gives NaN, where x86 gives the constant. The converter's `a > 0 ? a : 0` is right, but
  clang makes `fmaxnm` or `fminnm` of it at `-O1` and up, which differ for this one kind of NaN. Arithmetic never makes one: it takes data that is no float, such as
  the random states of `shard_diff.py`. A difference there of NaN against a constant is this. `-ftrapping-math` avoids it, but we do not use it.
- **Handles must be multiples of 4**, as on Windows. With consecutive numbers the game hung at the
  start screen or not, depending only on how many handles came before: one extra event was enough.
  It looked like a timing fault for a long time, because every change to the waits moved the numbers.
- An x86 `lock` instruction is a full barrier. The arm64 atomic it became is not: a later load may
  pass its store. `full_barriers` in `shards.py` adds the barrier.
- Windows has a message queue per thread. With one for all, the main loop took the window's messages.
- `VirtualQueryEx` must fail above the user address space. The game lists its modules with it at
  each song start, and one thread per start never finished.
- Check our own tools before blaming the game. Twice a full table in the profiler looked
  like a hot spot.

## Graphics

- The game uses Direct3D 11 with DXBC shaders at run time. The Direct3D 12 imports are not used.
- Metal code must be built with ARC, and AppKit calls must run on the main thread, so
  WinMain has its own thread.
- A shader input marked `nointerpolation` must be `flat` in Metal. The game passes each object's
  index into the material buffer in one; blended, every object got entry 0's colours.
- A shader new to this Mac takes about 75 ms to compile (up to 180 seen), a new pipeline about 10. macOS remembers both,
  so stalls from them show only the first time. To test as a new player, move `local.rsplus.native` out of
  the folder `getconf DARWIN_USER_CACHE_DIR` prints.
- Metal has no buffer format with three components (`R32G32B32`). The game keeps particle positions
  in one. Dropped, all particles land on one spot and add up to a bright fog. `runtime.py` widens
  them to four.
- The dark blue and light blue stripes on the note highway are the game's current look. Videos from
  2022 show it black.
- `frame NAME` in the driver file (`PC_DRIVE=1`) saves the picture after every draw of one frame.
- Never wait for the GPU on a `Map` with DISCARD. Upstream did on every fourth one, in mid-frame.
- The Workshop draws with Direct2D and DirectWrite (`native/pc_draw*.m`) and shows its picture with `Present1`, a call the
  game never makes. It lay beyond the end of our table and landed in another object's `Release`.
- The Workshop asks for the screen's DPI and passes it on, but draws one unit to a pixel whatever it is. On a Retina
  screen everything was half size. So it is told 96 DPI and one pixel to a point, and we draw as finely as the screen allows.
- **Metal and Direct3D differ in small things** that showed only where a shader used them. The pixel shader's position has 1/w in
  Metal and w in Direct3D; Metal's vertex and instance numbers include the first one drawn, Direct3D's do not; an empty texture
  slot reads 0, 0, 0, 0 in both.
- For anti-aliasing, a shader that reads a multisample texture gets both kinds in Metal, one of them empty: the game binds a
  plain one to the same shader when the setting is off. The M2 has 2 and 4 samples, not 8. The game picks 4 by itself.
- Never wait for the GPU when one buffer is copied to another. The game does it once a frame, and the wait took 8 to 10 ms of it
  with anti-aliasing. `buf_copy` in `runtime.py` copies at once what only the program has written, and leaves the rest to the GPU.
- The Workshop has Direct2D effects of its own, with pixel shaders (`native/pc_effect.m` runs them). Their textures must repeat the edge
  outside the picture; transparent there, half of every loading bar was missing.
- Graphics print `[gap]` in the log for anything we leave out, always.
- If the current layer falls short: DXMT (LGPL) first, then Mullion (LGPL).
- The game moves its lists one row for each wheel message, however large, and ignores one of less than a notch (120).
- The Workshop redraws only when a message comes. Windows sends `WM_ENABLE` when a window is unblocked, and a mouse move to the window under the
  pointer when the one above it closes; without them the page kept its last picture.
- With 4x anti-aliasing most of the GPU's time at full resolution went into moving targets between its tile memory and the Mac's. What
  helped (`passes` in `runtime.py`): a clear becomes the next pass's load action, the averaging of samples happens at the end of the pass that drew
  them, and targets the program never touches are private. Together 14.1 ms a frame became 7.3 at 2940 x 1912 on an M2.
- Adding up the time of each command buffer counts overlaps twice, and at a fixed rate the GPU clocks itself down. Compare with `free 1`
  and `fps` (`native/pc_drive.m`), which count the time that the GPU was busy at all.
- Playtest in the Workshop plays the real highway in the game with no guitar and without the noise measurement: the way to test it.
- The bar at the top of a song: grey blocks for the parts, white only in the part being played, dots where a part played at full level has gone by
  (YouTube 8-vouQxPmr8, pkwLf3ubj2I). In Playtest it is white from end to end; Ubisoft's own guide shows it so (NsBErMn_NyA at 0:55).

## Audio

- The game can choose an input **channel** only with ASIO. With WASAPI it chooses a device, so
  `pc_audio.c` offers each channel of an interface as a mono device of its own.
- The game's PortAudio asks for `IAudioClient3`, passes interfaces between threads with
  `CoMarshalInterThreadInterfaceInStream`, and needs six `avrt.dll` functions. If any of
  these fails it drops the device or reopens it every second.
- It asks for `IAudioEndpointVolume` on inputs too. Without it, connecting an interface ends in
  "Connection timed out".
- With the Rocksmith cable connected, choosing another interface also ends in "Connection timed out", with no call to
  our sound code. Unplug the cable and open the page again, and it connects. A cable that comes or goes closes the page.
- MIDI: the game asks `midiInGetDevCapsA` for the 92-byte form, and opens a keyboard plugged in later only after
  `WM_DEVICECHANGE`. Without that message: "Connection timed out".
- The input to reconnect at start is `ConnectedDeviceInputHistory` in the game's save file, matched
  by name. The device name in `state.cfg` is not used for that. The default audio endpoint does not switch the instrument from MIDI to guitar.
- Core Audio can report an unknown transport for an external audio interface. Ranking USB above the Mac's selected external input can put a gamepad microphone first.
- It reads `VID_xxxx` and `PID_xxxx` from device properties to recognise interfaces.
- The menu starts in shared mode and then switches to exclusive event mode.
- MacBook speakers add about 23 ms (1,094 frames) that no buffer setting changes. An interface's
  own output reports about 100.
- One signal must wake one thread. Upstream woke every `WaitForMultipleObjects` in the process on
  every `SetEvent`, and the game's two real-time audio threads wait that way: about 305,000 thread
  switches a second. `MsgWaitForMultipleObjects` also returned at once, so the window thread never slept.
- `sample` stops the game for a moment and makes hundreds of audio gaps of its own. Do not measure
  sound while it runs.
- Without microphone permission macOS delivers silence, with no error.
- The unmodified engine asks for 128 frames, whatever the smallest period it is told. At 48 kHz with 16-frame device cycles, we can ask
  for output with 32 frames left instead of 64 (`lead` in `pc_audio.c`). A late answer adds a device cycle to that margin.
  In one muted straight-through test, delay was 8.4 ms at 16 frames and 9.8 ms at 32. Polling instead of waiting for
  events on a real-time thread can cause dropouts in the test itself and raise the margin.
- The game reads input when it makes output. A buffer has to be ready 0.5 ms before output is asked for.
  The input queue returns the oldest block. When the mixer falls behind, one write per read keeps the backlog
  indefinitely. Each extra block at 48 kHz costs 2.67 ms at 128 frames or 1.33 ms at 64 frames. Skipping a write
  removes a block. With none to spare the reader gets no input that turn.
- At 64 frames the mixer sometimes took fewer than 1,500 blocks in two seconds while capture kept delivering
  1,500. A full input queue can discard some of them. One block ready at the read gave a median 24 ms to the
  processed sound, 13 gave 40 ms and 19 gave 48 ms. Core Audio reported no dropouts during these spikes.
  Checking for a spare only once every few seconds can leave a delay for many seconds.
- The guitar mixer runs on a separate thread from both real-time PortAudio callbacks. Its original interactive
  priority can leave it waiting to run even after the event is granted. In a 9.98 ms interval between reads,
  8.56 ms elapsed between grant and return from the wait. The mixer used 0.21 ms of CPU time. Some long
  gaps also occurred outside waits. In a 34.4 ms gap the thread used only 0.51 ms of CPU time.
- On Home, one continuous synthetic low E spanned all three intervals below. The game used 64 frames,
  the device 32 and the queue target was 2. A late wake is at least 1 ms from grant to return for the
  longest call between reads. No device underruns or short mixer reads occurred in any interval.

  | Mixer scheduling | Duration | Intervals ≥ 2 ms | Late wakes | Longest measured wake |
  |---|---|---|---|---|
  | Original | 60 s | 26 | 24 | 8.558 ms |
  | Real-time | 120 s | 0 | 0 | 0.021 ms |
  | Original again | 60 s | 20 | 8 | 5.337 ms |

  Eight corrections at the start of the real-time interval cleared a pre-existing backlog. In the last
  110 seconds, all 82,231 reads with known depth had one block ready. Another 323 had wrapped cursors.
  These are scheduling and queue measurements. They do not measure total delay to the headphones.
- The engine sets the output block at initialization. The guitar opens its own PortAudio stream with a separate size.
  At 64 frames the offline output callback runs 750 times per second at 48 kHz, even with a 128-frame shared buffer.
  In a muted straight-through test with a 32-frame device period, 64-frame blocks took 8.4 ms and 128 took 9.8 ms.
  Restoring or changing the output device can set the engine back to 128 while the guitar keeps sending 64.
  Check both callback sizes after sign-in. The 64-frame mode also handles device selection in `pc_audio_engine.inc`.
- **Audio Engine Buffer Size** (`numrefillsinvoice` in `state.cfg`) sets the output queue target in blocks.
  In 1.33.0 the engine replaces 0 and 1 with **4**. At 2, the menu minimum, it asks for two blocks when empty,
  one with one ready and none with two ready. At 48 kHz two 128-frame blocks cover 5.33 ms. Actual occupancy varies.
  The menu had output dropouts with a file value of 1 and 16-frame device cycles. That run changed both settings.
- At 2, `ping` attributes about 18 ms to the game. It subtracts the mean input and output waits from the time to
  the first output above its detection threshold. This includes scheduling, queues and the onset of the processed sound.
  The table gives milliseconds between Core Audio timestamps, excluding any extra delay in the hardware.

  | Sound delay, and the game's buffer setting | Input | Game | Output | Total |
  |---|---|---|---|---|
  | Before our part was made smaller, at 4 | 3.7 | 24.2 | 6.8 | 34.8 |
  | "Short" (64 frames), at 2 | 3.7 | 18.6 | 5.5 | 27.8 |
  | "Very short" (32 frames), at 2 | 3.7 | 17.8 | 4.2 | 25.8 |

- At 64 frames in both directions, 32-frame device cycles and a queue target of 2, the Home screen gave the
  following individual click times with and without clearing the measured backlog during silence. Each row covers
  75 clicks in the same session. A batch reading of 24 ms can hide individual late clicks.

  | Input queue handling | Median | 95th percentile | Maximum |
  |---|---|---|---|
  | Periodic skip | 37 ms | 48 ms | 48 ms |
  | Skip on measured surplus | 24 ms | 24 ms | 41 ms |

  On Settings with the surplus check, 44 of 45 clicks took 23.5–24 ms, one took 46 ms. An isolated late
  response can still occur before recovery.
- With real-time mixer scheduling at the same settings, 71 of 75 Home clicks took 24 ms and four took
  23 ms. All five batches averaged the output waveform to a 24 ms onset. Input accounted for 3.1 ms,
  the game 16.2–16.3 ms and output 4.6–4.7 ms. The envelope estimator gave 24–24.5 ms on the clicks.
- During a full song with live guitar, the passive match gave 26 ms in 28 four-second windows and 26.5 ms
  in 32. Seven windows were ambiguous. The 268-second analysis interval was estimated from the levels
  around the backing track. A single 3.13 ms read interval near the start left two blocks ready once.
  The other 200,198 reads of known depth had one block ready, and 785 wrapped. There were no short
  reads, backlog corrections or device underruns. The song and Home used different sounds and timing
  methods. Their difference alone does not establish a processing cost for gameplay.
- With a continuous synthetic low E on Home, no quiet skips fired. With only quiet skips enabled, the mixer
  held 26 blocks for about 20 seconds (25 extra, or 33 ms). With active recovery, two stalls left 19 and
  21 extra blocks. Both cleared in 13–15 seconds. The input ran at 513/512 speed (3.38 cents sharp) while
  catching up. There were no short mixer reads. The table excludes wrapped reads of unknown depth and
  up to one block still being recovered in capture. The stalls differed between intervals, so the counts
  do not show whether recovery affects the frequency of stalls or output underruns.

  | Recovery | Duration | Reads with one block ready, of known depths | Median blocks | 95th percentile | Output callbacks short |
  |---|---|---|---|---|---|
  | Quiet only | 50 s | 24.8% | 10 | 26 | 24 |
  | Also while playing | 100 s | 74.7% | 1 | 17 | 0 |
- The Mac's microphone and speakers share one clock (the same clock domain). A virtual or USB device has its own.
- To follow a clock, steer by when a buffer's last frame came in. When the program is told of a buffer only moves in steps
  of a whole device cycle, 1.3 ms, and steering by that chases the steps.
- An interface at 44.1 kHz costs about 0.7 ms more on the input, and nothing measurable in total (10.4 to 10.5 ms against 10.3 to 10.6, without the game).

## Sign-in and network

- The game's own app ID refuses an e-mail sign-in: a redirect to a test server, then 403,
  error 9999. `web.py` uses the ID of another Ubisoft app, which can stop working any day.
  `PC_UBI_APPID` overrides it.
- Ubisoft's page `connect.ubisoft.com/login?appId=ID` opens for any ID, so that it opens proves
  nothing. It signs in through `POST /v3/profiles/sessions` with that ID, as `web.py` does.
  Ubisoft knows the game's ID as "Ibex PC", with no web sign-in settings; the page's own ID
  has none either, so that proves nothing too. In a normal browser the page gives the ticket
  only to approved addresses.
- A session made under that other ID works at `public-ubiservices.ubi.com`, but the game's
  server refuses it: `/v1/session/id` at `public-api-retail.ib.ubi.com` gives 401, error
  203001. A session from Ubisoft Connect gets 200 there. A bad ticket gave 401 with error
  2003, so this is a different refusal. The game then shows "Sorry, we're having trouble
  connecting to our servers" with Retry and Cancel, and no error code.
- **The way in:** `POST /v3/profiles/sessions` with `Authorization: ubi_v1 t=TICKET`, the game's
  ID in `Ubi-AppId` and an empty body returns a session under the game's own ID. Ubisoft's
  sign-in page renews tickets with the same call. The game's server answers 200 to that session.
- **Steam and the like** are registered to `connect.ubisoft.com`, so only Ubisoft's page can use them. The app ID decides which buttons
  it has: `connect.ubisoft.com/v2/webauth/public/config?appId=ID` says so without an account. `1068ef52-dfd2-4e62-8ac9-37a47e6c0b78` has
  Facebook, Xbox, PlayStation, Twitch and Steam; it is in the page's own script, whose it is is not known. `web.py`'s other ID has none, and the game's is
  invalid there. No ID we know has Google or Apple.
- The page ends by going to `nextUrl`, and leaves the session in its `localStorage`: `PRODloginData`, and `PRODrememberMe` with the
  remember-me token. By its script it asks for that token only with an e-mail sign-in.
  After a Facebook sign-in with a two-step code we got one all the same, from the page or from our own request (`_ask_to_remember`; the log does not say which).
  `rm_v1` with it, under the page's app ID, gives a session that the game's server accepts.
- **A session from that page works:** traded for one under the game's ID, the game's server answers 200.
- Ubisoft's check for robots (DataDome) stopped the first click on Log in: the page's `/v3/profiles/sessions` is under it. After the check is passed the page does not
  send the sign-in again (`replayAfterChallenge:!1`) and says nothing. The second click, in the same window, went through. The other services' sign-ins use the same request.
- A Steam account that is not linked to a Ubisoft account ends on the page's `/login-error` (401, error 1208), without an offer to link it. For the other services
  the page's script offers to link them.
- `DELETE /v3/profiles/sessions` with the remember-me token answers 405. Ubisoft's page uses it
  only to end an open session. So logging out forgets the token here; it does not cancel it there.
- `pc_net.c` answers the game's own `POST /v3/profiles/sessions`. The game's library reads
  the status through `CURLINFO_RESPONSE_CODE`, so that must say 200 too, or it shows
  UNISON-01 (raised at `0x7001ca5157`).
- UNISON-07 with HTTP 401 meant a bad ticket.
- `Ibex-live-core.ubisoft.org:51000` does not exist. It is an old default in the game and
  the menu works without it. Do not chase it.
- The real services are `public-ubiservices.ubi.com`, `public-api-retail.ib.ubi.com` and
  the websocket at `public-ws-ubiservices.ubi.com`.
- The save file goes through Ubisoft Connect's library (`UPC_StorageFile*`), which we answer with a
  local file in `My Games/Rocksmith+/savegames`. It is not synced with Ubisoft's cloud, so settings
  made on a PC do not appear here.
- **The subscription.** Ubisoft's answer (`/v1/Subscription/nocache`) lists the products that the account owns, and the game
  compares them with 30 product IDs of its own. The protector had taken those out of the program, and we answered with empty
  texts, so every subscription looked expired. They are in the player's copy: the protector keeps a table of all such texts,
  opened by the same seed as the data key, and `datakey.py` reads it (64 texts of the game). `PC_SUBSCRIPTION=1` logs the
  shape of the answer. A `[decrypt] WARN: unknown protected string` in the log means that something is missing again.
- A few answers of 403 from `rocksmith.cdn.ubi.com` in a long run are normal: the game then asks `/v2/cdn/token` for a new pass and tries again.
- BASS-03 is the offline message. INTONE-01 means the song needs a subscription.
- **Buying.** On a PC the game buys through Ubisoft Connect's overlay (`UPC_StoreCheckout`, `UPC_StoreProductDetailsShow`,
  `UPC_OverlayMicroAppShow`; [Ubisoft](https://www.ubisoft.com/help/rocksmith-plus/purchases-and-rewards/article/purchasing-your-rocksmith-subscription/000103019)
  says the same). We have no overlay, so nothing could ever be bought. These calls now fail and show a message (`pc_app.c`).
  At the start the game asks only for the prices (`UPC_StoreProductListGet`), and only without a subscription. "Get Premium" then
  made none of these calls: the game showed an empty page that Escape did not leave, and our message did not come. That was
  while the product IDs were empty texts, which may be why; else it is the refused price list. Try it with a free account. A web page the game asks for is not opened either; the log has its host.
- Directory searches (`FindFirstFile` and friends) must be serialised. Without that the
  first download of menu pictures crashed.
- `remotelog` is Ubisoft's own library telling how its requests for the shop's lists went: level Info, status Success. `events` tells of the start,
  the pages opened and the time played.

## The window

- The runtime lists the same SDL gamepads through XInput and DirectInput. With both, an idle pad can reclaim
  navigation between mouse events. Both mouse button messages arrive but the game ignores the click. List
  gamepads through XInput alone in the game. Keep DirectInput for keyboards and mice.
- Controller navigation can call `ClipCursor` with a zero-size rectangle at the screen centre. Keep absolute
  motion for these requests. SDL relative mode would recentre the Mac pointer.
- The game's own window has no sizing border (style `0x96CA0000` windowed, `0x86000000` full screen), and `WM_SIZE` does not
  make it change its picture's size. Only its settings do. So `pc_frame.m` scales the finished picture.
- Never wait for macOS' full-screen change inside a block on the main queue, as `SDL_SetWindowFullscreen` does: the change
  needs that queue, and the start hangs, though not every time. `toggleFullScreen:` from the run loop is safe.
- Setting an `NSWindow`'s `styleMask` without its full-screen bit while it is in full screen raises an exception.
  `SDL_SetWindowBordered` does that. So nothing but `pc_frame.m` changes the game's window: its own calls end in `pc_frame_full`
  and `pc_frame_covers`.
- `CAMetalLayer.displaySyncEnabled` does not hold frames back while the window is on another Space or covered. `pc_frame_pace` does.
- The game ends when its window is asked to close (WM_CLOSE). It ignores a bare WM_QUIT.
- Asked to quit within about half a minute of a signed-in start, the game hung once: its main thread waited in a loop of its own shutdown
  (`fn_7000f9a6c0`) and all others slept. Offline it does not happen.
- The game crashes (reads address 0xa0) if the Workshop goes away during a playtest. On Windows the Workshop's main window is locked by a dialog
  then, so it cannot be closed; Cmd+Q now respects that. The dialog ignores WM_CLOSE. "End Playtest" in the game's pause menu closes it.
- The Workshop opens a song without the game if a stand-in at `loop-16153` in the `RSPLUS_BESIDE` folder sends every message back as it came. Without
  an answer it gives up after 3 seconds.

## The installed app

- macOS refuses to change, and then to run, programs inside an app that is replaced while one of them runs. `build_app.py`
  makes the new app beside the old one. The updater replaces the app only when nothing runs from it.
- Homebrew's SDL and Capstone are built for the newest macOS only; the app has the projects' own builds.

## Steam's download

- `steam_osx +download_depot APP DEPOT MANIFEST` hands the command to the Steam that is running. Nothing shows in Steam's
  window; `logs/console_log.txt` says when it starts, ends or fails. A failure line names no depot.
- The files go to `Steam.AppBundle/Steam/Contents/MacOS/steamapps/content/app_2834910/depot_2834911`. `content` may be a link to
  another disk. Files are made at their full length first, so progress is the blocks on disk.
- Steam checks files that are there already and fetches only what is missing: seconds for a complete copy.

## Another version of the game

- Ubisoft Connect installs its own build of the game: another exe, the same code and data, but every protector section is
  different. The key of the data archive is the same text, stored in another place with another seed.
- Every function of the protector that we replace is reached by a direct call or jump from ordinary code. So `places.py` finds
  it by the code around that call, although nothing of the function itself is the same.
- A call to Windows is 6 bytes; the protector writes its own call of 5 and an odd byte before or after it, and which one changes
  from build to build.
- Which byte it is also decides where functions are entered in their middle, so each build tests other paths of the converter.
  A switch read from such a place can have cases before it.
- The addresses in this file are those of Steam's 1.33.0.
