# Rocksmith+ native for Mac

Read `docs/development.md` for how it works and `PLAN.md` for what is next. `README.md` is for players: plain words, no
internals.
`docs/findings.md` has facts that were expensive to learn; check it before investigating.

## Rules

- No Wine, Ubisoft Connect, CrossOver or Windows VM in the product or in new work.
- Never commit or print: game files or code made from them, `sdfkey.txt`, tickets,
  sessions, passwords, e-mail addresses, or this Mac's paths (they go in `local.env`).
- Sessions stay in memory. The saved login is a token in the Keychain, never a password.
- The game may reach only Ubisoft's hosts, through `app/gateway.py`.
- Only the user signs in. No fake account or subscription results.
- Anti-tamper checks that only decide whether to exit: skip them, do not reproduce them.
- Log results that matter in `docs/progress.md`, not every step. Say plainly what was not
  tested. Change `README.md` and `docs/development.md` only when what they say is no longer true.

## Working on it

- An edit to `recomp/shards.py`, `regs.py`, `cpu64.h` or `runtime64.h` converts all 358 shards
  again and recompiles those that changed (1 to 20 minutes). So does one to `lift.py` or `lift64.py`, after
  about 80 seconds of lifting. Other changes take seconds.
- Test: `python3 tests/test_login.py`, `python3 tests/test_websignin.py`, `python3 tests/test_datakey.py`, `python3 tests/test_imports.py`, `python3 tests/test_lift.py`, `python3 tests/test_places.py`, `python3 tests/test_install.py`, `python3 tests/test_update.py`, `python3 tests/test_launch.py`, `./tests/net_test.sh`, `./tests/time_test.sh`, `./tests/audio_test.sh` and `./tests/midi_test.sh` (also `--asan`; with no build running), after a change to
  the conversion `tests/shard_diff.py`, then a run with `PC_AUDIO_MUTE=1`.
- `PC_FRAMES=2` slows the game down. Do not quote its frame rate.
- The build and runs share `$RSPLUS_WORK`: one build or game at a time.
