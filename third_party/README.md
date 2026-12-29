# x64-mac-recomp

From https://github.com/Zertrox123/x64-mac-recomp at commit
`fe80b6be70dc9bce83606bfe0e92b2472a52d990` (MIT, see its LICENSE). Only `runtime/` and the
tools we use are here. Our changes:

- `runtime/cpu64.h`: shifts and logic operations clear AF; float to integer gives what x86 gives for huge, infinite and NaN values.
- `runtime/win32_crt_extra.c`: a real `GetFileInformationByHandleEx`.
- `runtime/win32_64.c`: `MultiByteToWideChar` takes the default code pages as UTF-8.
- `tools/lift64.py`: `int3` returns instead of aborting; `xadd` with the same register twice; the float conversions of `cpu64.h`.
- `runtime/vulkan64_gen.inc`: generated file, not used by this build.

`recomp/runtime.py` downloads the newer `d3d11_metal.m` and `dxbc_msl.*` from commit
`2df977f0fc06de17ca60663c32b47708cdab1087` and checks their hashes.
