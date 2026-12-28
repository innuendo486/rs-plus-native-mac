# Other projects' programs in the app

`python3 app/parts.py` fetches them into `$RSPLUS_PARTS` and checks their hashes; `python3 app/build_app.py` puts the
app together. They are separate programs, not in the repository. 

| Part | Version | What for | Licence |
|---|---|---|---|
| [python-build-standalone](https://github.com/astral-sh/python-build-standalone) | 3.12.16 | Runs the converter, the installer and the launcher | PSF, and those of the libraries in it |
| [Capstone](https://www.capstone-engine.org) | 5.0.9 | Reads the game's machine code | BSD |
| [SDL](https://github.com/libsdl-org/SDL) | 2.32.10 | The game's window, mouse and controllers | zlib |

The texts are in the app's `Contents/Resources/licences` (menu: Licences).

The compiler is not in the app: the player installs Apple's Command Line Tools, and `app/compiler.py` looks for them.

Missing before the first release: the texts of the libraries built into Python (OpenSSL, xz, libffi, libedit, zstd and others).
python-build-standalone should have them in the folder `licenses` of its `full` archives; the smaller one for this version is
`cpython-3.12.16+20261215-aarch64-apple-darwin-debug-full.tar.zst` (28 MB). Not downloaded or looked into yet.
