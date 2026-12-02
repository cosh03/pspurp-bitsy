# chaintest

Stand-in for the PSPURP launcher: tests "run this game, then return" for any player.
Copy `EBOOT.PBP` to `ms0:/PSP/GAME/PSPURP/EBOOT.PBP` (with `kernel_functions.prx` next to it) and write
`chain.txt` there (`eboot=` player, optional `argv0=`, one `arg=` per argument, optional `auto=1`); it appends
its own path as the last argument, shows the arguments it got and a RETURNED screen when the player
chain-loads it back, and logs everything to `chaintest.log`. X = launch, O / HOME = quit.
Build: `./sync.sh` in the repo root, then `tools/chaintest/build.sh` on the build host.
