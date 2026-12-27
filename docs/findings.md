# Findings

Facts that were expensive to learn. Addresses are for Steam depot 2834911, manifest
`1431947728722367729`, as seen in the running build (the image starts at `0x7000000000`).
The full history is in the earlier repository, `rs-plus`: `docs/pc-next.md`,
`docs/pc-live-backend.md`, `docs/pc-native-login.md` and `tools/win-unpack/README.md`.

## Copy protection

- The exe on disk is packed with VMProtect. Its real sections are empty in the file and
  are unpacked in memory at process start, before the game's own code, Steam or any sign-in.
- We start at the game's real entry point, `0x7002b7c7d8`, and skip the protector's
  loader (`PC_SKIP_PROTECTOR=1`, set by the launcher). The road through that loader was a
  dead end.
- The protector replaced each call to a Windows function with a call to a stub.
  `imports.py` resolves all 6,151 stubs to 591 functions.
- `0x700663688c` decrypts strings and `0x70066368cd` frees them. We answer both. WinMain
  uses them for exactly two strings, the key and IV of `sdf.sdftoc`; with empty ones the
  engine quits silently.
- Two protected functions run for a minute in the emulator and their results are ignored:
  the archive checksum `0x700572e2fb` and part of the crash reporter `0x70064c5d45`.
  `skip_protected()` skips them. `0x700570f80a`, called once at start-up from
  `0x7000af6685`, takes 6 seconds and also ends in a null jump. It may be the same kind.
- Anti-debugging is a timing check on RDTSC. The emulator returns a slow counter.
- A shift or a logic operation must clear AF. The recompiler left it stale, which broke
  the protector's arithmetic. Fixed in `third_party`.

## Recompiled code

- If a call returns somewhere other than the next instruction, the function gives up its C
  frame and the dispatcher takes over (`rt_diverged`). This happens whenever emulated code
  calls lifted code, and the rest of that function then ran in the emulator. The user
  interface's script interpreter (`0x700026b600`) suffered most.
- Functions missed by the first lift are mostly small ones without an unwind record,
  reached only through a pointer. `extra.py` finds and lifts 1,303 of them. That removed
  nearly all of the problem above: in 30 seconds offline, entries into the emulator from
  game code fell from about 4.8 million (5.4 s) to 4,469.
- Every function can also be entered at each of its return sites (`pc_resume`), which
  brought that to 1,282 (under 0.01 s). It matters where a missing function remains.
- The frame rate at the offline message did not change (about 28 fps), so something else
  sets it.
- Check our own tools before blaming the game. Twice a full table in the profiler looked
  like a hot spot.

## Graphics

- The game uses Direct3D 11 with DXBC shaders at run time. The Direct3D 12 imports are not used.
- Metal code must be built with ARC, and AppKit calls must run on the main thread, so
  WinMain has its own thread.
- If the current layer falls short: DXMT (LGPL) first, then Mullion (LGPL).

## Audio

- The game's PortAudio asks for `IAudioClient3`, passes interfaces between threads with
  `CoMarshalInterThreadInterfaceInStream`, and needs six `avrt.dll` functions. If any of
  these fails it drops the device or reopens it every second.
- It reads `VID_xxxx` and `PID_xxxx` from device properties to recognise interfaces.
- The menu starts in shared mode and then switches to exclusive event mode, 128 frames.
- Without microphone permission macOS delivers silence, with no error.

## Sign-in and network

- The game's own app ID refuses an e-mail sign-in: a redirect to a test server, then 403,
  error 9999. `web.py` uses the ID of another Ubisoft app, which can stop working any day.
  `PC_UBI_APPID` overrides it.
- `pc_net.c` answers the game's own `POST /v3/profiles/sessions`. The game's library reads
  the status through `CURLINFO_RESPONSE_CODE`, so that must say 200 too, or it shows
  UNISON-01 (raised at `0x7001ca5157`).
- UNISON-07 with HTTP 401 meant a bad ticket.
- `Ibex-live-core.ubisoft.org:51000` does not exist. It is an old default in the game and
  the menu works without it. Do not chase it.
- The real services are `public-ubiservices.ubi.com`, `public-api-retail.ib.ubi.com` and
  the websocket at `public-ws-ubiservices.ubi.com`.
- BASS-03 is the offline message. INTONE-01 means the song needs a subscription.
- Directory searches (`FindFirstFile` and friends) must be serialised. Without that the
  first download of menu pictures crashed.
