# Brothers in Arms: Hell's Highway — Third Person Perspective Mod

A native C++ proxy DLL (`dinput8.dll`) mod that brings a true over-the-shoulder **Third-Person Perspective** to the single-player campaign of **Brothers in Arms: Hell's Highway**.

## Features (v1.4.4)
- **Over-the-Shoulder Camera:** Toggle between first-person and third-person view on the fly (`F5`).
- **Full 3P Movement Animations:** Working strafing, sprinting, and obstacle vaulting animations in single-player without T-poses.
- **Multiplayer Weapon Animation Support:** Supports proper two-handed/one-handed weapon grips, aiming, and reloading when spawning multiplayer weapon definitions via console.

## Installation (For Players)
1. Download the latest release (`dinput8.dll`) from the [Releases](../../releases) page, [ModDB](https://www.moddb.com/games/brothers-in-arms-hells-highway/downloads/third-person-perspective1), or [Nexus Mods](https://www.nexusmods.com/brothersinarmshellshighway/mods/19?tab=description).
2. Place `dinput8.dll` into your game's binary folder (where `biahh.exe` is located):
   ```text
   <Game Directory>\Binaries\
   ```
3. Launch the game and press **`F5`** during gameplay to toggle Third-Person Perspective.

3. Launch the game and press **`F5`** during gameplay to toggle Third-Person Perspective.

### Enabling Full Weapon Animations in Single-Player
To get accurate weapon grips and animations in single-player (`v1.4.4`), open the in-game console and spawn the multiplayer (`_MP`) variants of the weapons using the `givedataitem` command (e.g. `givedataitem d_weapons.US.US_Thompson_MP`). See the mod pages on Nexus Mods or ModDB for the complete list of commands: https://www.nexusmods.com/brothersinarmshellshighway/mods/19?tab=description; https://www.moddb.com/games/brothers-in-arms-hells-highway/downloads/third-person-perspective1.

## How to Build from Source (For Developers & Moderators)
This project is built as a standard 32-bit (`x86`) Windows DLL using **Microsoft Visual Studio** (C++ Desktop Development workload):

1. Clone or download this repository.
2. Open `dinput8.slnx` in **Visual Studio 2022 / 2026**.
3. Set the solution configuration to **`Release`** and platform to **`x86`** (`Win32`).
4. Build the solution (`Build -> Build Solution` or `Ctrl + Shift + B`).
5. The compiled `dinput8.dll` will be output to the `Release\` folder.

## License
This project is licensed under the [MIT License](LICENSE).
