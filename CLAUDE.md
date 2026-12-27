# Rocksmith+ native for Mac

Read `README.md` for how it works and `PLAN.md` for what is next.
`docs/findings.md` has facts that were expensive to learn; check it before investigating.

## Rules

- No Wine, Ubisoft Connect, CrossOver or Windows VM in the product or in new work.
- Never commit or print: game files or code made from them, `sdfkey.txt`, tickets,
  sessions, passwords, e-mail addresses, or this Mac's paths (they go in `local.env`).
- Sessions stay in memory. The saved login is a token in the Keychain, never a password.
- The game may reach only Ubisoft's hosts, through `app/gateway.py`.
- Only the user signs in. No fake account or subscription results.
- `$RSPLUS_LIFTED` and `$RSPLUS_IMAGE` are read only.
- Anti-tamper checks that only decide whether to exit: skip them, do not reproduce them.
- When something works or changes, update `README.md` and its progress log. Say plainly
  what was not tested.

## Working on it

- Any edit to `recomp/shards.py`, `cpu64.h` or `runtime64.h` recompiles all 357 shards
  (10 to 20 minutes). Other changes take seconds.
- Test: `python3 tests/test_login.py`, `./tests/audio_test.sh` (also `--asan`), then a run with `PC_AUDIO_MUTE=1`.
- `PC_FRAMES=2` and `PC_VMPROF=1` slow the game down. Do not quote their frame rates.
- The build and runs share `$RSPLUS_WORK`: one build or game at a time.
