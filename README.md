# Mixed Input mods

_A reusable toolkit for achieving Mixed Input, by forcing analog character movement from a DirectInput gamepad, while leaving mouse input untouched, and the game UI/HUD stays in KBM mode._

## Supported Games

| Title | Engine | Hook method | Steam Build ID | Last tested |
| :--- | :--- | :--- | :--- | :--- |
| Control | Northlight | `winmm.dll` | [21225456](https://steamdb.info/app/870780/patchnotes/) | 2026-12 |
| Dead Space (2023) | Frostbite | `dinput8.dll` | [10602756](https://steamdb.info/app/1693980/patchnotes/) | 2026-11 |
| Dusk | Unity | `version.dll` | [18105507](https://steamdb.info/app/519860/patchnotes/) | 2026-12 |
| Dying Light 2 | C-Engine | `version.dll` | [26889205](https://steamdb.info/app/534380/patchnotes/) | 2026-12 |
| Enshrouded | Holistic | `dinput8.dll` | [27063612](https://steamdb.info/app/1203620/patchnotes/) | 2026-12 |
| Enter the Gungeon | Unity | `version.dll` | [3829397](https://steamdb.info/app/311690/patchnotes/) | 2026-12 |
| Horizon Forbidden West | Decima | `version.dll` | [14835813](https://steamdb.info/app/2420110/patchnotes/) | 2026-11 |
| Horizon Zero Dawn | Decima | `version.dll` | [17237254](https://steamdb.info/app/2561580/patchnotes/) | 2026-12 |
| Metro Exodus | 4A Engine | `dinput8.dll` | [6544595](https://steamdb.info/app/412020/patchnotes/) | 2026-12 |
| Outer Wilds | Unity | `version.dll` | [20230391](https://steamdb.info/app/753640/patchnotes/) | 2026-12 |
| Pragmata | RE Engine | `REFramework` | [24543093](https://steamdb.info/app/3357650/patchnotes/) | 2026-12 |
| Prodeus | Unity | `version.dll` | [9679369](https://steamdb.info/app/964800/patchnotes/) | 2026-12 |
| Resident Evil 2 (2019) | RE Engine | `version.dll` | [11636119](https://steamdb.info/app/883710/patchnotes/) | 2026-12 |
| Roboquest | Unreal Engine | `version.dll` | [22092854](https://steamdb.info/app/692890/patchnotes/) | 2026-12 |
| The Witcher 3 | REDengine | `dinput8.dll` | [26940956](https://steamdb.info/app/292030/patchnotes/) | 2026-11 |
| White Knuckle | Unity | `version.dll` | [27166601](https://steamdb.info/app/3195790/patchnotes/) | 2026-12 |

## Intro

Some game developers are ignoring players now use handhelds or controllers with trackpads/gyro mouse emulation, making the old assumptions about gamepad input obsolete.

For games without mixed input support, other mods attempt to solve the issue by forcing mouse input into the gamepad logic (overriding thumbstick or native gyro), or by tapping into the input switching mechanism of the game. These solutions are non-ideal, as many times there is hardcoded deadzone and acceleration, and requires figuring out per-game exploits.

This mod toolkit aims for a much more universal solution, without messing with the mouse input, but injecting analog character movement as if it was coming from the keyboard. Providing boilerplate that can be reused by many different games.

DirectInput is used because most games ignore it, so there is no need to mess with how each game processes XInput.

## How it works

Most games have a `move(float x, float y)` function or equivalent, that is eventually called when using a gamepad or a keyboard.

```
                    +-------------------+                            +-----------+
Mouse ------------> |                   | --> look(0.10f, 0.20f) --> |           |
                    |                   |                            |           |
Xinput gamepad ---> | Input/UI switcher | --> move(0.75f, 0,25f) --> | Character |
                    |                   |                            |           |
Keyboard ---------> |                   | --> move(0.0f, 1.0f) ----> |           |
                    +-------------------+                            +-----------+
```


This mod calls the move function with analog values from a DirectInput gamepad, but in a way the game thinks the input is still coming from a keyboard.
```
                    +-------------------+                            +-----------+
Mouse ------------> |                   | --> look(0.10f, 0.20f) --> |           |
                    |                   |                            |           |
Xinput gamepad --X  | Input/UI switcher |                            | Character |
                    |                   |                            |           |
Keyboard ---------> |                   | --> move(0.75f, 0,25f) --> |           |
                    +-------------------+      ^                     +-----------+
                                               |
DirectInput gamepad ---------------------------+
```

## Limitations
- Player must have a DirectInput capable gamepad, or emulate one.
- Player is expected to use a gamepad profile in which all other buttons (but thumbstick) are mapped to keyboard keys.
- Steam Input must be disabled (since otherwise it translates DirectInput into XInput).
- The UI/HUD of the game will remain in KBM mode.
- No support for gamepad analog triggers for now.
- Linux support is not tested.

## Dev prerequisites

- **Windows:**
  ```powershell
  winget install -e --id ezwinports.make
  make install
  ```

- **Linux:**
  ```sh
  sudo apt-get install make
  make install
  ```

## Dev commands

| Command | Description |
| :--- | :--- |
| `make install` | Install dependencies such as MinGW-w64 |
| `make` | Build all game mods into respective `build/<game>/<proxy>.dll` |
| `make <game>` | Build any specific game target. |
| `make verify` | Build all targets and verify DLL dependencies. |
| `make clean` | Delete the `build/` output directory. |

## Legal

- This project is non-profit and is not intended for commercial use or financial gain. It is provided for educational, informational, entertainment, and personal use only.
- This software was developed using legally acquired software and requires a valid, legally obtained Steam copy of the base game to function.
- This software operates alongside the original game files at runtime. It does not modify, patch, or redistribute any proprietary game executables or copyrighted assets.
- No digital rights management (DRM), anti-tamper, or copy-protection mechanisms were broken, bypassed, or circumvented during the development of this software, nor does this tool bypass such protections at runtime.
- Analysis of the original game executables is strictly limited to input-handling logic for the sole purpose of achieving better interoperability with external hardware and software.
- This software is provided 'as is' without warranty of any kind, express or implied, including but not limited to the warranties of merchantability, fitness for a particular purpose, and noninfringement. In no event shall the authors be liable for any claim, damages, or other liability arising from its use.

## Slop warning

This piece of garbage software was created with generative AI (obviously) and I'm sorry.

I review and clean up all code, trying my best to check the AI is not doing anything crazy or dangerous, but there are many magic numbers/structs that I could not validate myself, and overall mystery code that I had to trust not to be hallucinated.

There is an effort to maintain bloat to the minimum, but removing all bloat becomes exponentially more tedious.

I don't claim authorship of this code, credit belongs to the open-source community whose code was ingested by AI models without attribution or respect for their original software licenses.

I'm not sure if I will maintain this statistical regurgitation long term, so game updates and new games' support may never come, if you (or your pet AI) read this in the future, I only hope this garbage is somewhat useful to you.
