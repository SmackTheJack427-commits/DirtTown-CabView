# Cab View for Dirt Town

Move your head around inside a machine's cab: lean left and right, forward and back, up and down from the seat to see
past the boom, over the blade or down the side of the tracks. Set every control for the keyboard and for a controller
in its own in-game menu.

Cab View only changes your own camera. Nothing is sent to other players, so it is safe in multiplayer and nobody else
needs it.

## Requirements

- **Dirt Town Mod Loader 4.1 or newer** (by veilednet): <https://github.com/veilednet/DirtTownModLoader>.
  Cab View is a code mod for this loader (a `.dll` the loader runs); it does nothing without it. It does not need the
  loader's `extended luau` setting.
- **Dirt Town 0.2.0, game id `d92831bb5c11`**: the **staging5** branch, Steam build 27700264. The id is shown on the
  game's main menu. On any other build the loader leaves Cab View off (the log says so), and it needs an update after
  a game patch.
- Windows (64-bit).
- For controller bindings: an Xbox-style (XInput) controller.

## Install

1. Install the Dirt Town Mod Loader and check that the game starts with it.
2. Download this repository (green **Code** button > **Download ZIP**) and copy the **`cab_view`** folder, with
   `cab_view.dll` and `mod.toml` in it, into the game's `mods` folder:
   `...\steamapps\common\Dirt Town\mods\cab_view\`
3. Start the game. `mods\modloader.log` should have the line `cab_view: 2.5 ready`.

To remove it, delete the `mods\cab_view` folder (or rename it to start with `_`).

## Use

Sit in any machine and hold the keys. Defaults:

| Action | Keyboard | Controller |
|---|---|---|
| Look left / right | Ctrl+Left / Ctrl+Right | not set |
| Lean forward / back | Ctrl+Up / Ctrl+Down | not set |
| Raise / lower head | Ctrl+PageUp / Ctrl+PageDown | not set |
| Back to the seat | Ctrl+Home | not set |
| Open the menu | **Ctrl+End** | not set |

Face straight ahead when you press **Back to the seat**: that becomes the cab's forward.

### The menu (Ctrl+End)

- **Controls**: every action has a keyboard and a controller binding. Click one and press what you want: a key, with
  Ctrl, Alt or Shift if you like, or one controller button, or two held together (for example **LB + D-pad Left**).
  Triggers and stick directions count too. Right-click a binding to clear it. Esc cancels. A binding used by two
  actions shows in red.
- **Movement**: how fast your head moves and how far it may go from the seat.
- **When you get out**: keep your head where you put it, or go back to the seat.
- **Which views it moves**: every camera view of the machine, or only the cab seat.

The game still reacts to controller buttons too, so a two-button combination (hold LB or RB, then press another
button) avoids doing the game's own action at the same time.

Everything is saved to `mod_configs\cab_view.ini` as you change it and works at once. You can edit that file by hand as
well; **Reset all to defaults** in the menu puts everything back.

## Building

The release `cab_view.dll` is in `cab_view/`. To build it yourself (any OS, with [zig](https://ziglang.org) through
`pip install ziglang`):

```
git clone --depth 1 --branch v1.92.9-docking https://github.com/ocornut/imgui.git third_party/imgui-1.92.9-docking
./build.sh
```

The menu draws in the game's own Dear ImGui context, so it must be built with **exactly Dear ImGui 1.92.9 (docking
branch)** and the loader's `sdk/imconfig_game.h`. Another version can crash the game.

- `src/cab_view.c`: the camera: finds the cab's own axes and moves the game's eye each frame.
- `src/cv_ui.cpp`: the menu and the keyboard / controller bindings.
- `sdk/`: the Dirt Town Mod Loader's SDK headers (`modloader.h`, `paper.h`, `imconfig_game.h`), MIT, by veilednet.

## AI disclosure

This mod was made with the help of AI (Anthropic's Claude), which assisted with writing the code, the menu and this
README. It was directed and tested in game by SmackTheJack427. As with any mod, use it at your own risk and report
anything that goes wrong in the repository's Issues.

## Licence

Cab View is MIT-licensed (see `LICENSE`). It includes Dear ImGui (MIT, Omar Cornut) and the Dirt Town Mod Loader SDK
headers (MIT, veilednet); their licences are in `licenses/`.

`cab_view.dll` 2.5 SHA-256: `0a04bd1f42e049a368f3a6519bcbbe98f9e887987c34f82aba4da0d03ae5ae53`
