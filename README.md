# RAMY Engine

[![Language](https://img.shields.io/badge/C%2B%2B-17-blue.svg)](https://en.cppreference.com/w/cpp/17)
[![Graphics API](https://img.shields.io/badge/OpenGL-4.6-red.svg)](https://www.opengl.org/)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-lightgrey.svg)](https://microsoft.com)
[![License](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

A procedural world engine and its editor, written from scratch in C++17 and OpenGL 4.6. Connect nodes to build mountains, rivers, forests, cities and interiors; light them with a real-time renderer; walk through them with a first-person player; add behaviour in Lua.

![Autumn landscape](docs/images/autumn.jpg)

**[Quick start](#quick-start)** · **[Tutorial](#tutorial-a-small-forest-to-walk-in)** · **[User guide](docs/UserGuide.md)** · **[Scripting in Lua](docs/Scripting.md)** · **[Problems](#problems)**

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

## Tutorial: a small forest to walk in

About fifteen minutes, from an empty scene. Everything it uses is in the repository.

[1. The window](#1-the-window) · [2. Moving around](#2-moving-around) · [3. Moving objects](#3-moving-objects) · [4. Land from nodes](#4-land-from-nodes) · [5. Grass and rock](#5-grass-and-rock) · [6. Trees](#6-trees) · [7. Walk in it](#7-walk-in-it)

### 1. The window

Start the engine and press **Empty scene** in the Welcome window. (**File > New Scene** does the same later.) You get a flat plane, a cube and a sun.

![The parts of the window](docs/images/tutorial-window.jpg)

| | |
|---|---|
| **1** Hierarchy | Everything in the scene |
| **2** Viewport | The scene itself |
| **3** Inspector | The settings of what is selected |
| **4** Project | Your files: models, textures, scripts, scenes |
| **5** Node Editor | Its tab is next to Project. Graphs that build worlds |
| **6** Play | Runs the game, as does F5 |

### 2. Moving around

Keep the mouse over the viewport.

| Do this | To |
|---|---|
| Hold the **right mouse button** and move the mouse | Look around |
| Hold it and press **W A S D** | Fly |
| Hold it and press **Q** or **E** | Go down or up |
| Hold it and turn the **wheel** | Fly slower or faster. **Shift** is a quick boost |
| Hold the **middle button** | Slide sideways |
| Hold **Alt** and the **left button** | Circle around the target |
| Turn the **wheel** alone | Get closer or further |
| Select something and press **F** | Look at it |

Lost? Click **Cube** in the Hierarchy and press **F**.

### 3. Moving objects

Click the cube. Three arrows appear: drag one to move the cube along it, or a small square to move it along two at once.

- **W** move, **E** rotate, **R** scale. They mean this only while the right button is *not* held.
- Hold **Ctrl** while dragging to move in steps.
- Exact numbers go into **Transform** in the Inspector.
- **Ctrl+D** duplicates, **Delete** deletes, **Ctrl+Z** undoes anything.

When you have played enough, select the cube and press **H** to hide it.

### 4. Land from nodes

A graph is a recipe. Each node does one thing and hands its result to the next, left to right. This one reads the plane, bends it into hills and writes it back.

Open the **Node Editor** tab. Drag the edge above it upwards for more room.

1. Drag **Plane** from the Hierarchy into the empty graph. It becomes a **Scene Object** node.
2. Press on its **Mesh** pin **(1)**, drag to the right and let go over empty space. A menu **(2)** lists the nodes that fit. Type `perlin` and press **Enter**: the new node is already connected.

   ![Dragging out of a pin opens the list of nodes](docs/images/tutorial-link.jpg)

3. In the same way, drag from the **Mesh** pin on the right of Perlin Noise, type `mesh output` and press **Enter**.
4. Set the numbers of **Perlin Noise (1)**. Drag a number sideways, or double-click it to type:

   | Amplitude | Frequency | Octaves | Persistence | Seed |
   |---|---|---|---|---|
   | 14 | 2.5 | 6 | 0.4 | 7 |

5. **Mesh Output (2)** can stay as it is. Press **Execute Pipeline (3)**.

![The finished graph and the land it makes](docs/images/tutorial-terrain.jpg)

Change a number and execute again: the land is made anew. Amplitude is the height of the hills, frequency how many there are, and another seed gives another land. Nothing happens until you execute. The yellow *changed since the last run* reminds you.

In the graph, the wheel zooms, dragging with the middle or right button slides the view, **F** shows everything when nothing is selected, and **Delete** removes the selected nodes. Pins of the same colour fit together.

### 5. Grass and rock

<img align="right" width="290" src="docs/images/tutorial-layers.jpg" alt="Two texture layers in the Inspector">

1. Select **Plane**. In the Inspector press **+ Add Layer**.
2. In the **Project** panel open `Textures/roads` and drag `grass_park.jpg` onto the **Diffuse** square of Layer 0. Set **Tiling** to 20.
3. Press **+ Add Layer** again. Drag `Textures/terrain/rock/albedo.jpg` onto the **Diffuse** of Layer 1 and set **Tiling** to 10.
4. Set **Blend** of Layer 1 to **Slope**, with **Slope Min** 0.05 and **Slope Max** 0.15. Rock now shows only where the ground is steep.
5. For daylight, select **Sun** in the Hierarchy and set its **Rotation** to P 40, Y -110. P is how high it stands: near 0 is sunset, below 0 is night.

<br clear="right">

### 6. Trees

First one tree to copy:

1. Drag `Models/Tree.obj` from the Project panel into the viewport. In the Inspector set its **Scale** to 2, 2, 2.
2. In the Hierarchy open **Tree (Root)** with the small arrow. It has two parts. Drag `Textures/Tree/bark_0021.jpg` onto the **Diffuse** of **Tree_Batch_0**, and `Textures/Tree/DB2X2_L01.png` onto that of **Tree_Batch_1**.

   ![The tree and its two parts](docs/images/tutorial-tree.jpg)

3. Select **Tree (Root)** and press **H**. The original only serves as the model for the others.

Then the graph:

4. Drag from the **Mesh** output of Perlin Noise again, to an empty place, and add `scatter`. One output can feed many nodes. Set **Count** to 150 **(1)**.
5. Drag from the **Points** of Scatter and add `spawn instances` **(2)**.
6. Drag **Tree (Root)** from the Hierarchy into the graph **(3)** and connect its **Object** pin to **Objects** of Spawn Instances.
7. **Execute Pipeline**. If the graph is untidy, **Arrange** puts it in order.

![The graph with trees](docs/images/tutorial-forest-graph.jpg)

![The forest](docs/images/tutorial-forest.jpg)

### 7. Walk in it

1. Select **Plane** and choose **Add Component > MeshCollider**. Without it the player falls through the ground.
2. Look at a free spot of grass and choose **GameObject > Player**.
3. Press **F5**, then open the **Game** tab.

**W A S D** and the mouse walk and look, **Space** jumps, **Shift** runs, **Ctrl** crouches. **Esc** gives the mouse back, **F5** stops. **F11** hides the panels.

![Walking through the forest](docs/images/tutorial-play.jpg)

Save with **Ctrl+S**.

### What next

- Put **Landscape Erosion** between Perlin Noise and what follows it, for valleys instead of plain hills.
- Put **Filter Points** between Scatter and Spawn Instances, to keep trees off steep ground.
- **Templates > Alpine Valleys, Rivers and Lakes** in a new scene is a finished graph for a large landscape.
- The [user guide](docs/UserGuide.md) lists every node group, and [Scripting in Lua](docs/Scripting.md) makes objects do things. **F1** shows every shortcut.

## Sample scenes

The Welcome window opens them. The geometry that graphs generate is not kept in Git: after a clone press **Execute Pipeline** in the Node Editor once and save.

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
