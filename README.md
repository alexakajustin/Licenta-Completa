# RAMY Engine

[![Language](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![Graphics API](https://img.shields.io/badge/OpenGL-4.6-red.svg)](https://www.opengl.org/)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-lightgrey.svg)](https://microsoft.com)
[![License](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

A procedural world engine and its editor, written from scratch in C++17 and OpenGL 4.6. Connect nodes to build mountains, rivers, forests, cities and interiors; light them with a real-time renderer; walk through them with a first-person player; add behaviour in Lua.

![Autumn landscape](docs/images/autumn.jpg)

**[User guide](docs/UserGuide.md)** · **[Scripting in Lua](docs/Scripting.md)** · **[Quick start](#quick-start)** · **[Problems](#problems)**

## What it does

**Worlds from node graphs.** Perlin noise, landscape and hydraulic erosion, rivers and lakes that follow the terrain, texture layers by height and slope, scattered vegetation with proximity rules, city grids, buildings, furnished interiors, solar systems. A script can run the same graph around the player without end.

**Rendering.**
- GPU culling and level of detail for hundreds of thousands of instances, with impostors for distant trees
- Cascaded shadows, voxel-traced global illumination, GTAO, screen-space and planar reflections
- Physical sky, volumetric clouds with shadows, volumetric fog, god rays
- Water with refraction, foam, caustics and stable reflections
- Temporal anti-aliasing, auto exposure, bloom, neutral / AgX / ACES tone mapping
- Render scale, dynamic resolution and four quality levels

**Gameplay.** Jolt rigid bodies and colliders, a first-person controller, Lua 5.4 scripts with an editor inside (completion, checks, F7 to compile), 2D and 3D sound.

**Editor.** Dockable panels, undo for everything (objects, graphs, settings), searchable hierarchy, console, automatic copies of unsaved work.

![The editor](docs/images/editor.jpg)

## What you need

| | |
|---|---|
| System | Windows 10 or 11, 64-bit |
| Graphics card | OpenGL 4.6, with a current driver. Developed on a Radeon RX 6700 XT |
| Compiler | Visual Studio **2026** with *Desktop development with C++* (toolset v145) |
| CMake | A version that knows Visual Studio 2026 (the one in the Visual Studio Installer does) |
| Disk | About 5 GB for the repository and its history, plus the build |

## Quick start

1. Clone the repository. It is large, so leave out the history if you do not need it:
   ```powershell
   git clone --depth 1 <repository address>
   ```
2. Run `setup.bat` once. It builds the Jolt Physics library for Release and Debug.
3. Open `Project/OPENGL-Course/Real OpenGL Project.sln`, choose **Release** and **x64**, and press F5.

Debug works too but is many times slower: use it to find bugs, not to judge speed. The Win32 configurations are not supported.

## The first five minutes

1. The Welcome window lists the sample scenes. Open **City**, then press **Execute Pipeline** in the Node Editor: the geometry that graphs generate is not kept in Git, so it has to be made once. Save, and it is there next time.
2. Hold the **right mouse button** over the scene and fly with **W A S D**, **Q** and **E**. The mouse wheel changes the speed.
3. Click an object, press **F** to look at it, and **W**, **E** or **R** to move, rotate or scale it.
4. Make your own land: **File > New Scene**, then **Templates > Alpine Valleys, Rivers and Lakes**, then **Execute Pipeline** in the Node Editor.
5. Add **GameObject > Player**, press **F5**, and walk.

**F1** shows every shortcut. The [user guide](docs/UserGuide.md) goes on from here.

## Sample scenes

| Scene | Shows | In the repository |
|---|---|---|
| Mountain | Terrain, water, trees | The graph: press Execute Pipeline once. |
| City | Streets and buildings from a graph | The graph: press Execute Pipeline once |
| Interior | Rooms and furniture from a graph | The graph: press Execute Pipeline once |
| Solar System | Planets and orbits | The graph: press Execute Pipeline once |
| Physics Test | Bodies, colliders, player, scripts | Yes |
| Sponza | The classic atrium | Its textures and scene file, without the geometry |
| Ultimate Scene | The autumn landscape above | The scene only. Its models and textures are downloaded and built by a script, see below |
| San Miguel | Heavy architecture | No, too large |

To get the assets of the Ultimate Scene, with Python 3 installed:

```powershell
cd "Project/OPENGL-Course/Real OpenGL Project"
pip install numpy pillow scipy pyfqmr
python Tools/build_ultimate_scene_assets.py
```

## Problems

**`cannot open file 'Jolt.lib'`** — `setup.bat` has not run, or did not finish.

**`could not create the new file tracking log file`** — the path of the folder is too long for the build tools. Clone nearer to the root of the disk, such as `C:\dev\ramy`.

**`The build tools for v145 cannot be found`** — the project needs Visual Studio 2026.

**`RuntimeLibrary mismatch`** — Jolt was built by hand without `-DUSE_STATIC_MSVC_RUNTIME_LIBRARY=OFF`. Delete `External Libs/joltphysics/Build/VS2026_CL` and run `setup.bat`.

**"The engine needs … OpenGL 4.6"** — update the graphics driver. On a laptop with two graphics cards, choose the fast one for this program.

**It is slow** — build Release, then open **Window > Graphics Settings** and choose a lower quality, or turn on Dynamic Resolution. **Window > Profiler** shows which pass costs the time.

**Objects are missing after cloning or moving a scene** — the `.mesh` and `.inst` files beside the scene's `.json` belong to it. Move them together, or press **Execute Pipeline** to make generated ones again. The Console names each missing file.

**It crashed** — the report is in `Crashes/`, the log in `ramy.log`, and an automatic copy of unsaved work in `Autosave/`. All are inside `Project/OPENGL-Course/Real OpenGL Project`.

## Limits

- Windows only
- One sun, three point lights and three spot lights per scene
- Five texture layers per object
- Games run inside the editor: there is no export to a standalone program

## For developers

The engine is in `Project/OPENGL-Course/Real OpenGL Project`:

| Folder | Holds |
|---|---|
| `Core` | Window, input, camera, assets, scripting |
| `Rendering`, `Lighting` | The renderer and its passes |
| `Scene` | Objects, components, saving, undo |
| `Nodes`, `Procedural` | The node graph and its generators |
| `Editor` | Panels, theme, console |
| `Simulation` | Physics |
| `Assets/Shaders`, `Shaders` | GLSL |
| `Tests` | Unit tests |

`GEMINI.md` in that folder describes the architecture in detail.

To run the tests, build the configuration **Check Unit Test | x64** and start it from the project folder. They need a real graphics card, but show no window.

The bachelor's thesis this project began as is in `Licenta`.

## Built with

[GLFW](https://www.glfw.org/), [GLEW](https://glew.sourceforge.net/), [GLM](https://github.com/g-truc/glm), [Dear ImGui](https://github.com/ocornut/imgui), [ImNodes](https://github.com/Nelarius/imnodes), [Assimp](https://github.com/assimp/assimp), [Jolt Physics](https://github.com/jrouwe/JoltPhysics), [Lua](https://www.lua.org/), [sol2](https://github.com/ThePhD/sol2), [miniaudio](https://miniaud.io/), [nlohmann/json](https://github.com/nlohmann/json), [stb](https://github.com/nothings/stb), [doctest](https://github.com/doctest/doctest).

The code is under the [MIT license](LICENSE). Models and textures belong to their authors and keep their own licenses.
