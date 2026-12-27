# Hyprsnow

Hyprland plugin for interactive desktop snowfall. Snow collects on windows, follows rounded ledges, and falls when pushed past an edge or when its window closes. [Lunara](https://github.com/solynxdev/lunara) adds snowfall controls and gives snow the geometry of its widgets and visualizer.

## Install with hyprpm

Hyprsnow 0.3.2 was tested with Hyprland 0.57.2. Install CMake, a C++26 compiler, the matching Hyprland development headers, Wayland development files, and nlohmann-json.

```sh
hyprpm update
hyprpm add https://github.com/solynxdev/hyprsnow
hyprpm enable hyprsnow
```

Use `hyprpm disable hyprsnow` to unload it. To restore enabled plugins at login, call `hl.exec_cmd("hyprpm reload")` from your Hyprland startup handler. If Lunara's `scripts/load-hyprsnow` is already in that handler, it reloads hyprpm for you.

In Lunara, open **Settings → Extras**, enable the **Hyprsnow plugin**, choose **Hyprsnow** or **Auto** as the renderer, and turn on **Falling snow**. Use `hyprctl hyprsnow:status` to see per-monitor activity.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

Licensed under the [GNU AGPL v3](LICENSE). The desktop snow's layered appearance was inspired by [spinualexandru/hyprsnow](https://github.com/spinualexandru/hyprsnow).
