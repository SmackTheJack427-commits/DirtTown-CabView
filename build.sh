#!/bin/bash
# Builds cab_view/cab_view.dll with zig (any OS): `pip install ziglang`, then ./build.sh
# Needs Dear ImGui 1.92.9 docking, exactly: the game is built with it and the menu draws in the game's own context.
#   git clone --depth 1 --branch v1.92.9-docking https://github.com/ocornut/imgui.git third_party/imgui-1.92.9-docking
set -e
cd "$(dirname "$0")"
I=third_party/imgui-1.92.9-docking; O=build; mkdir -p $O
[ -f $I/imgui.cpp ] || { echo "Dear ImGui 1.92.9 docking is missing: see the clone line at the top of build.sh"; exit 1; }
CFG="-I$I -Isdk -DIMGUI_USER_CONFIG=\"imconfig_game.h\""
T="-target x86_64-windows-gnu"
for f in imgui imgui_draw imgui_tables imgui_widgets; do
  [ -f $O/$f.o ] || python3 -m ziglang c++ $T -std=c++20 -O2 -DNDEBUG -w $CFG -c $I/$f.cpp -o $O/$f.o
done
python3 -m ziglang c++ $T -std=c++20 -O2 -DNDEBUG $CFG -c src/cv_ui.cpp -o $O/cv_ui.o
python3 -m ziglang cc $T -O2 -DNDEBUG -Isdk -c src/cab_view.c -o $O/cab_view.o
python3 -m ziglang c++ $T -shared -s -o cab_view/cab_view.dll $O/cab_view.o $O/cv_ui.o $O/imgui.o $O/imgui_draw.o $O/imgui_tables.o $O/imgui_widgets.o -luser32
echo built cab_view/cab_view.dll
