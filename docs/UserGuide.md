# User guide

New here? The [tutorial](../README.md#tutorial-a-small-forest-to-walk-in) builds a small forest step by step, with pictures.

[The window](#the-window) · [Moving around](#moving-around) · [Objects](#objects) · [Models and textures](#models-and-textures) · [Building worlds with nodes](#building-worlds-with-nodes) · [Playing](#playing) · [Graphics and speed](#graphics-and-speed) · [Saving](#saving) · [Shortcuts](#shortcuts)

## The window

![The editor](images/editor.jpg)

| Panel | For |
|---|---|
| **Hierarchy** (left) | Every object and light. Search, rename, hide, drag one onto another |
| **Viewport** (middle) | The **Scene** tab for editing, the **Game** tab while playing |
| **Inspector** (right) | What the selected object is made of |
| **Project** (below) | Files: models, textures, materials, scripts, sounds, scenes |
| **Node Editor** (below) | Graphs that generate worlds |
| **Console** (below) | Messages, warnings and errors. The line at the bottom of the window shows the latest problem: click it |

More are in the **Window** menu: Graphics Settings, Script Editor, Profiler, Node Builder.

Drag a panel by its tab to put it somewhere else, or out of the window onto another monitor. **Window > Reset Layout** puts everything back. **F11** leaves only the viewport. **Window > Interface Size** makes everything larger or smaller.

## Moving around

| | |
|---|---|
| Right mouse + W A S D | Fly. Q and E go down and up, Shift is faster, the wheel changes the speed |
| Middle mouse | Slide sideways |
| Alt + left mouse | Circle around the target |
| Mouse wheel | Closer or further |
| F, or double-click in the Hierarchy | Look at the selection, from the same angle |
| Esc | Free look without holding a button; Esc again to stop |

## Objects

**Add** with the **GameObject** menu or the **+** in the Hierarchy. New objects appear on the surface in the middle of the view.

**Select** by clicking, with Ctrl or Shift to add more, or by dragging a box.

**Transform** with the handles: **W** move, **E** rotate, **R** scale. **X** switches between world and local axes, **Z** between the centre and the pivot. Hold **Ctrl** to snap. Exact numbers go into the Inspector.

**Group** by dragging an object onto another in the Hierarchy. A child moves with its parent. To take it out, drop it on the empty space below or use the right-click menu.

**Components** give an object behaviour. In the Inspector press **Add Component**:

| Component | Does |
|---|---|
| RigidBody | Falls, collides, can be pushed. *Static* never moves, *Kinematic* is moved by code |
| BoxCollider, CapsuleCollider, MeshCollider | The shape for collisions. With *Is Trigger* things pass through and scripts are told |
| Lua Script | Runs a script, see [Scripting](Scripting.md) |
| AudioSource | Plays a sound (`.wav`, `.mp3`, `.ogg`, `.flac`), the same everywhere or from its place |
| Player | The first-person player. One per scene |

Everything can be undone with **Ctrl+Z**, including graphs and graphics settings.

## Models and textures

Drag a model (`.obj`, `.fbx`, `.dae`, `.gltf`, `.glb`) from the Project panel into the viewport: it lands on what is under the mouse. The first import prepares levels of detail and can take a while. After that it is quick.

Drag a **material** (`.mat`) onto an object to apply it. Chrome, Dull, Flat, Plastic, Shiny, River and Water come with the engine.

An object can carry up to five **texture layers**, each with a colour, a normal and a height map. A layer covers everything, or only a range of heights (*Height*), of slopes (*Slope*), or both (*HeightSlope*): grass in the valleys, rock on the cliffs, snow on the peaks.

## Building worlds with nodes

A graph is a recipe: change a number and run it again.

### A landscape in two steps

1. **File > New Scene**, then **Templates > Alpine Valleys, Rivers and Lakes**.
2. In the Node Editor press **Execute Pipeline**. A progress window shows what is being made.

Templates open in their own tab when the current graph is not empty, so nothing of yours is overwritten.

### Working in the graph

- **Tab** or **Shift+A** adds a node. Type to search.
- Drag from an output to an input to connect them. The types have to match.
- **F** shows the selected nodes.
- **Execute Tab** runs this tab. **Execute Pipeline** runs all of them, left to right: terrain first, then what grows on it.
- Every kind of edit to the graph is undone with **Ctrl+Z**.

| Group | Nodes |
|---|---|
| Input | Scene Object, Scene Objects, Seed, Random Value, Float, Int, Bool, Vec3 |
| Terrain | Perlin Noise, Landscape Erosion, Hydraulic Erosion, Beautiful Erosion, River, Terrain Layer Mask |
| Points | Scatter, Filter Points, Object Filter, Proximity Filter |
| Output | Spawn Instances, Mesh Output |
| Mesh | Merge Mesh, Copy to Points |
| Generators | City Grid, Building Gen, Interior Gen, Solar System |
| Logic | Math, Compare, Branch |

### A forest

**Templates > Seeded Forest** has one, or build it: **Scene Object** (the terrain) → **Scatter** (how many, which slopes and heights) → **Spawn Instances** (the tree). A **Proximity Filter** in between keeps the trees off paths or out of the water. Instances are drawn together on the graphics card, so a hundred thousand are fine.

### Your own nodes

**Window > Node Builder** makes a new node out of existing operations. It is saved in `Assets/CustomNodes` and appears in the Add menu.

### A world without end

Attach `Assets/scripts/infinite_terrain.lua` to the terrain and press Play. The whole pipeline runs again for each piece of land around you, in the background, with rivers that continue from piece to piece.

## Playing

Press **F5** or **Play**. If the scene has a Player, open the **Game** tab to become them. The ground needs a **MeshCollider** (**Add Component** in the Inspector), or the player falls through it.

| | |
|---|---|
| W A S D, mouse | Walk, look |
| Space | Jump |
| Shift | Run |
| Ctrl or C | Crouch |
| Esc | Give the mouse back, and take it again |

While the game runs, the menu bar is purple. On **Stop**, objects return to where they were, and what scripts created or destroyed is undone. Other changes made by hand during play stay. Saving is off until you stop.

## Graphics and speed

**Window > Graphics Settings** starts with what matters most:

- **Low / Medium / High / Ultra** set shadows, reflections, lighting, fog, foliage and resolution together. Colours, sky and wind stay as they are.
- **Render Scale** draws the scene smaller and scales it up sharply. 70% is half the pixels.
- **Dynamic Resolution** does that by itself, only while the target frame rate is missed.
- **Frame Limit** and **VSync** keep the graphics card from working for nothing. While another program is in front the engine slows down by itself. Turn that off with *In the Background* if you record or measure.

The line at the bottom right shows the time the graphics card needs for a frame. For 60 frames per second it has to stay under 16.7 ms. **Window > Profiler** splits it by pass. What usually helps, in order:

1. Render scale, if the time falls with it (it nearly always does)
2. Shadow distance and resolution, with many trees
3. *Detail density* and *detail distance*, with grass
4. Global illumination quality
5. Water reflection resolution, near lakes

## Saving

**Ctrl+S** saves. A `*` after the scene's name means it has changes. The engine asks before they would be lost.

A scene is a `.json` file with `.mesh` and `.inst` files beside it, which hold geometry and scattered instances. **Keep them together.** Git ignores these two kinds in this repository, so a scene shared through Git arrives without them: send them separately, or run the graph again.

Three things protect your work:

- A save replaces the old file only when it is complete. A full disk or a crash leaves the last good one.
- The version before the last save stays beside the scene as `.json.bak`. Rename it to go back. Geometry files are not kept twice.
- Unsaved changes are copied to `Autosave` every five minutes. The interval is in the **File** menu.

## Shortcuts

**F1** shows them in the editor.

| | |
|---|---|
| Ctrl+S, Ctrl+Shift+S | Save, save as |
| Ctrl+O, Ctrl+N | Open, new |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+C, Ctrl+X, Ctrl+V | Copy, cut, paste |
| Ctrl+D | Duplicate |
| Ctrl+A | Select all |
| Delete | Delete |
| F2 | Rename |
| H | Hide or show |
| F | Look at the selection |
| W, E, R | Move, rotate, scale |
| X, Z | World or local axes, centre or pivot |
| F5 | Play, stop |
| F11 | Only the viewport |
