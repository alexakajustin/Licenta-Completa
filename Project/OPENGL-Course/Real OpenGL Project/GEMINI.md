# GEMINI.md — RAMY Procedural Engine

C++17 / OpenGL 4.3+–4.6 procedural 3D engine, scene editor, and node-based content creation tool (`Real OpenGL Project.sln` / `Real OpenGL Project.vcxproj`).

> Note: Root `../../README.md` mentions GLAD, but the codebase uses **GLEW** (`<GL/glew.h>`, `glew32.lib`, `glew32.dll`).

## Tech Stack & Dependencies

- **Language / Standard**: C++17 (`stdcpp17`), Visual Studio `v145` toolset, Windows (`x64` primary; `Win32` configs exist in `.vcxproj`).
- **Graphics & Windowing**: OpenGL 4.6 Core context (GLEW, GLFW, GLM, `stb_image.h`, `tiny_exr`).
- **Assets**: Assimp (`assimp-vc142-mt.lib`) with `.assbin` binary mesh caching in `Rendering/Model.cpp`.
- **UI**: Dear ImGui + ImNodes (ImGui `#version 460`; **non-docking branch** — `ImGuiConfigFlags_DockingEnable` is disabled, layout uses manual splitters in `EditorUI`), `nlohmann/json`.
- **Physics, Audio & Scripting**: Jolt Physics (`joltphysics` with `CharacterVirtual`), `miniaudio` (`External Libs/miniaudio/miniaudio.h`), Lua 5.4 + `sol2` (`ScriptApi` self-documenting registry).
- **Testing**: `External Libs/doctest.h`.

## Repository Layout

- Root (`Real OpenGL Project/`): `main.cpp`, `Application.{h,cpp}`, `GraphicsSettings.h`, `graphics_settings.json`, `CommonValues.h`, `Doxyfile`, `imgui.ini`.
- `Core/`: `AssetManager`, `ServiceLocator`, `ResourceHandle`, `AudioSystem`, `GpuDispatch`, `Window`, `Camera`, `Frustum`, `Transform`, `InputHandler`, `Grid2D`, `ScriptApi`, `ScriptEngine`, `PerformanceProfiler`.
- `Rendering/`: `Renderer`, `Shader`, `Material`, `Model`, `Mesh`, `MeshData`, `MeshSimplifier`, `PrimitiveGenerator`, `Texture`, `TextureLayer`, `InstancedGroup`, `LODPolicy`, `Impostor`, `SkyPass`, `PlanarReflection`, `CascadedShadowMap`, `OmniShadowMap`, `ShadowMap`, `CloudVolume`, `CloudShadows`, `Wind`, `Atmosphere`, `Skybox`, `GlobalIllumination`, `VolumetricFog`, `AmbientOcclusion` (GTAO), `Reflections` (SSR + probes), `TemporalAA`, `PostProcess`, `WaterFoamMap`.
- `Lighting/`: `Light`, `DirectionalLight`, `PointLight`, `SpotLight`, `LightObject`.
- `Scene/`: `SceneManager`, `SceneSerializer`, `GameObject`, `GameObjectRegistry`, `Component`, `Player`, `Planet`, `RigidBody`, `BoxCollider`, `CapsuleCollider`, `MeshCollider`, `AudioSource`, `LuaScriptComponent`, `WorldStreamerComponent`, `InfiniteRepeaterComponent`, `UndoManager`, `UndoActions`.
- `Simulation/`: `PhysicsSystem` (Jolt wrapper with fixed-timestep accumulator, `ContactListener` collision/trigger callbacks, `Raycast`/`RaycastAll`/`SphereCast`/`OverlapSphere`, `Layers::NON_MOVING=0`, `MOVING=1`), `FluidSimulation` (CPU 2D `Grid2D` shallow-water/erosion solver), `JoltCommon.h`.
- `Nodes/`: `NodeGraph`, `NodeValue`, `NodeRegistry`, `NodeParams`, `NodeAssets`, `NodeRandom`, `GenerationStack`, `GraphMigration`, `OutputNode`, `SceneInputNode`, `SceneObjectsNode`, `InfiniteRepeaterNode`, `CustomNode`, `CustomNodeDef`, `Operation`, `OperationRegistry`, `AllOperations.h`, `Nodes/Math/`, `Nodes/Operations/Op_*.h`.
- `Procedural/`: `ChunkWorld`, `TerrainChunks`, `WorldRivers`, `PerlinNoiseGenerator`, `PerlinNoiseNode`, `LandscapeErosionNode`, `LandscapeEvolution`, `FlowRouting`, `ParallelRows`, `HydraulicErosionNode`, `BeautifulErosionNode`, `DropletErosion.h`, `ThermalErosion.h`, `Noise3D.h`, `RiverNode`, `TerrainLayerMaskNode`, `ScatterNode`, `SpawnInstancesNode`, `CityGridNode`, `BuildingGenNode`, `InteriorGenNode`, `InteriorDecorators`, `InteriorStructure.h`, `RoomOccupancy`, `SolarSystemNode`.
- `Editor/`: `EditorUI`, `DebugOverlay`, `NodeEditorUI`, `NodeBuilderUI`, `ScriptEditor`, `ScriptAnalysis`, `ScriptReference`, `GenerationPipelineUI`, `AssetBrowser`, `TransformGizmo`, `EditorUndo.h`.
- `Assets/` & `Shaders/`: Shaders live in **`Assets/Shaders/`** (primary lookup in `AssetManager::GetShaderPath`, includes `.glsl` headers, PBR, sky/clouds, GI, fog, water, instancing, post-processing) and **`Shaders/`** (fallback lookup for shadows, picking, gizmos, icons, thumbnails, skybox). `Assets/` also holds `Scenes/`, `Materials/`, `Models/`, `Textures/`, `scripts/`, `CustomNodes/`.
- `Tests/`: `CoreTests.cpp`, `EngineTests.cpp`, `LightingTests.cpp`, `NodeGraphTests.cpp`, `NoiseTests.cpp`, `RenderTests.cpp`, `ResourceTests.cpp`, `ScriptEditorTests.cpp`, `ChunkWorldTests.cpp`, `WorldRiversTests.cpp`, `LandscapeTests.cpp`, `PhysicsAudioTests.cpp`, `PerformanceProfilerTests.cpp` (`#ifdef RUN_PERFORMANCE_TESTS`), plus `GISceneTest_tmp.cpp` / `GISettings_tmp.inl` (env-driven `GI_SCENE`/`GI_OUT` visual harness).
- `Tools/`: `build_ultimate_scene_assets.py` & `ultimate_scene_meshes.py` for fetching/preparing local CC0 assets for `Assets/Scenes/Ultimate_Scene`.

## Build & Testing

1. **Jolt Physics Pre-build** (required once before linking): must use dynamic MSVC CRT (`/MD`):
   ```bat
   cd "External Libs\joltphysics\Build"
   cmake_vs2026_cl.bat -DUSE_STATIC_MSVC_RUNTIME_LIBRARY=OFF
   cmake --build VS2026_CL --config Release --target Jolt
   cmake --build VS2026_CL --config Debug --target Jolt
   ```
2. **Project Build**: Build via Visual Studio (`Project/OPENGL-Course/Real OpenGL Project.sln`) or MSBuild (`Debug|x64`, `Release|x64`, `Check Unit Test|x64`).
   - **Adding Source Files**: All `.cpp`/`.h` files compiled by the target must be registered in `Real OpenGL Project.vcxproj` (and `.vcxproj.filters`).
3. **Unit Tests (`doctest`)**:
   - Compiled only under **`Check Unit Test|x64`** (defines `RUN_UNIT_TESTS` and links Jolt `Debug`).
   - `main.cpp` creates a **hidden 64x64 OpenGL 4.6 Core GLFW window** and registers a static `AssetManager` in `ServiceLocator` before running `doctest::Context`. Tests therefore **require an active GPU/OpenGL display context** (will fail headless).
   - Output binary: `x64\Check Unit Test\Real OpenGL Project.exe`.

## Critical Engine & GPU Contracts

### Frame Pipeline (`Application.cpp`)
1. Play Mode physics & Lua updates -> `UpdateImpostors` -> `UpdateWind`.
2. Shadow maps: `CascadedShadowMap` (1–4 cascades; with `shadowSpreadUpdates` the 2nd is redrawn every other frame, the further ones every 4th, sooner when the view leaves the room they were fitted with) + `OmniShadowMap` (point/spot shadows; `MAX_POINT_LIGHTS = 3`, `MAX_SPOT_LIGHTS = 3` in `CommonValues.h`).
3. `CloudShadowMap::Update` -> `UpdateAtmosphere` -> `GlobalIllumination::Update`.
4. `PlanarReflection` (the scene mirrored in the water nearest the camera: HDR `RGBA16F`, alpha = `exp(-distance / 100 m)` from `water_mirror_distance.frag`, `waterReflectionScale` of the viewport, 8 % wider than the view, without TAA's jitter; skipped while no water is in view or none of it passed the occlusion queries). Its sky is a second `SkyPass`, without the sun disc: the water adds the glint. Lakes and rivers share one shading model, `water_common.glsl` (`water.frag` / `river.frag` only build the normal and the coverage). Water is shaded at the pixel centre (`BeginWater()` takes the TAA jitter out) and the mirror is filtered over the pixel's footprint: per-pixel noise, ray marching to exact leaves or jitter in there makes the edges of the reflections flicker, TAA cannot average moving water.
5. Viewport HDR FBO (`RGBA16F` + `DEPTH_COMPONENT32F`, `20000.0f` far plane, `60.0f` FOV):
   - `SkyPass` (half-res raymarch through another sub-pixel point every frame -> `sky_temporal` gathers them at full resolution, finding each cloud again by its distance, the wind and the camera's way -> `sky_composite` draws the sun's disc, moon, stars and Milky Way behind the clouds; one instance per view, each with its own history)
   - Instanced groups that were visible last frame, then opaque objects (the terrain only shades what they leave free), Hi-Z, newly visible groups
   - `Renderer::RenderPass` (TAA-jittered projection, GPU culling via `compute_cull.glsl` + indirect draws)
   - `AmbientOcclusion` (GTAO) -> `Reflections` (SSR over probes) -> `Atmosphere::ApplyAerialPerspective` -> `VolumetricFog` (froxels) -> God Rays
6. `TemporalAA::Resolve` (Halton(2,3) 8-sample jitter, YCoCg clamping + Catmull-Rom, motion vectors in HDR attachment 1; reprojection by one clip-to-clip matrix built in double precision, never by way of world coordinates: far points drift) -> `PostProcess::Apply` (256x256 GPU log-lum auto-exposure, CAS sharpening, neutral/AgX/ACES tonemapping).
7. Editor icons, picking overlay, ImGui UI (`EditorUI`), and deferred scene/graph/play-mode transitions.

### Shader System (`Rendering/Shader.cpp`)
- **Custom `#include "file"`**: Resolved relative to the current shader directory first, then `Assets/Shaders/`.
- **Auto-Tessellation**: Passing `"river.vert"` to `Shader::CreateFromFiles` auto-attaches `river.tcs` and `river.tes` if present.
- **Dynamic Instancing**: `Renderer::GetInstancedShader()` patches standard shaders with `instanced_header.glsl`, neutralizes `model`/`instanceMatrix`, and dumps `debug_patched_shader.vert`/`.tes` to CWD.
- **NVIDIA Sampler Safety**: Never bind a `sampler2D` to a texture unit declared as `samplerCube` or `sampler2DArray` in the same shader (triggers silent `GL_INVALID_OPERATION` draw drops). `Shader` pre-initializes sampler uniforms on creation.
- **Engine-Managed Uniforms**: Any new engine-controlled uniform MUST be added to `Shader::IsEngineManagedUniform()` so `Material` inspection and `.mat` serialization do not snapshot or overwrite it.
- **Debug Abort**: The OpenGL debug callback in `Application.cpp` aborts on `"glUniform4f"` errors.

### GPU Binding Map (Do Not Collide)
- **UBOs** (`Shader::BindSharedBlocks`):
  - `5`: `WindBlock` (`wind.glsl`)
  - `6`: `CloudShadowBlock` (`180x180` 4-bit nibbles packed into `uvec4[1013]`, `5000.0f` m area)
  - `7`: `FrameBlock` (`frame.glsl`)
  - `8`: `GIBlock` (`gi_block.glsl`, nested toroidal voxel cascades + 2 ambient-cube probe cascades)
- **SSBOs**:
  - `0..9`: GPU compute culling (`compute_cull.glsl`; `1` = `VisibleInstances` / `VisibleInstancesLOD0`)
  - `10`: `GIProbes`
  - `11`: `LayerMasks` (6 bits per layer in fragment shader)
- **Reserved Texture Units**:
  - `0`: `theTexture` (diffuse) | `1`: `normalMap` | `2`: skybox/reflection cubemap | `3`: `directionalShadowMap` (`sampler2DArray`)
  - `4..9`: `omniShadowMaps[0..5].shadowMap` (`samplerCube`)
  - `10, 12, 24, 29, 31`: `textureLayers[0..4]` diffuse (`LAYER_DIFFUSE_UNITS` in `TextureLayer.h`)
  - `11, 13, 28, 30, 32`: `layerNormalMaps[0..4]` (`LAYER_NORMAL_UNITS`)
  - `14..15`: scene depth / reflection
  - `16..19, 33`: `layerDisplacementMaps[0..4]` (`LAYER_DISPLACEMENT_UNITS`)
  - `20`: `directionalShadowColorMap` | `21..23`: point shadow color | `25..27`: spot shadow color
  - `40..41`: 3D cloud noise, `45`: cloud weather map (`CloudVolume`) | `42..44`: Atmosphere transmittance/multiscatter/skyview LUTs

### Sky & Clouds
- **Clouds (`cloud_common.glsl`, shared by `volumetric_sky.frag` and `cloud_shadow_map.frag`)**: a ranked 2D weather map gives every cloud a smooth hull in metres (flat base, dome, thickness by size); 3D Worley noise carves billows out of it, then fine detail. The hull's depth is a distance, so the march leaps through empty sky: keep it one (sideways and up, not height alone) or towers break into stacked discs. Density changes belong there, so the shadows on the ground keep matching.
- **Light**: `Atmosphere` LUTs (Hillaire 2020); `SUN_PER_INTENSITY` ties `skyIntensity` to the sun that lights the scene. The atmosphere reddens the sun by itself: with it on, keep the sun light's own colour near white. Below -8 degrees the moon (`AtmoMoonDirection`) lights the clouds.

### Geometry, Instancing & Impostors
- **Vertex Layout (`MeshData.h`)**: Interleaved 14 floats: `pos(3) + uv(2) + normal(3) + tangent(3) + bitangent(3)`. `MeshData::TransformBy` multithreads above 1000 vertices; height queries use lazy thread-safe `heightCache`.
- **Instancing & LODs (`InstancedGroup.h`, `LODPolicy.h`)**: 32-byte `PackedInstance`, spatial chunking, shared CPU/GPU LOD policy (`LOD0..2` + `IMPOSTOR = 3`, `CULL_SCREEN_SIZE = 0.002f`, `CROSSFADE_WIDTH = 0.15f`). `rotAndFlags.w > 5.0` encodes instance selection on GPU. `foliageDepthPrepass` renders alpha-cutout depth before `GL_EQUAL` color pass.
- **Impostors**: 8x8 hemi-octahedral baked atlases (`albedo`, `data`, `material`) with coverage-preserving mips.
- **Terrain Layers**: `MAX_TEXTURE_LAYERS = 5`, `LayerBlendMode { Normal, Height, Slope, HeightSlope }`. `TextureLayer::breakRepetition` turns and shifts the texture in patches so the tiling does not show.

## Procedural Node Graph & Editor Conventions

- **Graph Evaluation (`Nodes/`)**:
  - `NodeValue` uses copy-on-write storage (`Float`, `Int`, `Bool`, `Vec2`, `Vec3`, `Mesh`, `Points`, `Objects`) with inline pin parameters.
  - `NodeContext` records `ownedObjects` and `ownedGroups`; keep generated scene entities registered there so re-evaluation cleans up prior outputs.
  - Graph serialization uses `FORMAT_VERSION = 2` with `GraphMigration`.
- **Terrain, Rivers & Lakes**:
  - `LandscapeErosionNode` (`landscape_erosion`) runs `LandscapeEvolution`: uplift against rivers cutting down (implicit stream power), sediment, rock strata, talus and glacial lakes, solved coarse to fine. `FlowRouting` drains every cell to the border, filling or crossing depressions.
  - `RiverNode` `network`: 0 = springs (old scenes), 1 = drainage, which draws the rivers and lakes the valleys were actually cut by. Use it after `landscape_erosion`.
  - `TerrainLayerMaskNode` also masks by the ground itself: valley floors, where water runs, crags and crests.
- **Adding Nodes**:
  - Built-in C++ nodes register in `NodeRegistry::Types()` (`Nodes/NodeRegistry.cpp`).
  - Reusable operations for `CustomNode` (`custom:<name>` definitions in `Assets/CustomNodes/*.json` via `NodeBuilderUI`) use `REGISTER_OPERATION(...)` inside `Nodes/Operations/Op_*.h` and must be included in `Nodes/AllOperations.h`.
- **Assets, Scene, Physics, Audio & Lua**:
  - Use `ServiceLocator::GetAssetManager()` for shader/texture/model loading; models load asynchronously (`LoadModelCPU` on worker thread -> `LoadModelGPU` on main thread in `AssetManager::Update()`).
  - Entering Play Mode snapshots scene transforms, resets physics accumulator/contacts, starts `AudioSource`s, and auto-attaches static `RigidBody` components to colliders; exiting Play Mode stops scripts/audio, cleans up `ChunkWorld`/spawned entities, and restores transforms.
  - `Player` uses `JPH::CharacterVirtual`, moved in pieces (`MoveStep`, at most 1/120 s and about half the capsule's radius) so behaviour does not depend on frame rate or speed: along the surface on the ground, up steps (`stepHeight`), up banks steeper than `maxSlopeAngle` when there is footing within `steepClimbHeight`, sliding otherwise. The camera hangs on a spring (`UpdateEye`). It works alongside a companion `RigidBody` so triggers and external movement scripts (`controlsMovement = false`) work seamlessly.
  - `RigidBody` draws dynamic/kinematic bodies between their last two physics steps (`PhysicsSystem::GetDrawnPose`); putting a body somewhere must go through `RigidBody::SetPosition` so it does not glide there. Body rotation follows `Transform` (Y, X, Z).
  - All Lua bindings MUST register through `ScriptApi::Class` / `ScriptApi::Table` (`Core/ScriptApi.h`) so `ScriptEditor` autocomplete and `ScriptAnalysis` stay synchronized. Exposed Lua tables/types include `vec2`/`vec3`/`vec4`, `Transform`, `GameObject`, `RigidBody`, `BoxCollider`, `CapsuleCollider`, `MeshCollider`, `Player`, `AudioSource`, `RaycastHit`, `Physics` (`Raycast`, `RaycastAll`, `SphereCast`, `OverlapSphere`, `GetGravity`/`SetGravity`), `Audio` (`Play`, `PlayAt`, `StopAll`, `SetMasterVolume`/`GetMasterVolume`), `Scene`, `Assets`, `Resource`, `Script`, `Time`, `Camera`, `Graph`, `Terrain`, `World`, and `Input`; lifecycle hooks are `Start()`, `Update(dt)`, `OnStop()`, `OnCollisionEnter(other, hit)`, `OnCollisionStay(other, hit)`, `OnCollisionExit(other)`, `OnTriggerEnter(other)`, `OnTriggerStay(other)`, `OnTriggerExit(other)`.
  - `ScriptEditor` (`Window -> Script Editor`) provides an in-engine multi-tab Lua editor accepting drag-and-drop payloads (`ASSET_PATH`, `MATERIAL_PATH`, `SCRIPT_PATH`, `SCENE_OBJECT_INDEX`) from `AssetBrowser` and Scene Hierarchy.
  - Viewport picking uses **screen points** (not framebuffer pixels) to stay accurate under High-DPI scaling (`InputHandler.cpp`).
  - Settings persist via `Application::{Load,Save}GraphicsSettings` to `graphics_settings.json`.

## Coding Conventions

- Preserve existing comments and docstrings (`Doxyfile` is present at the project root).
- Keep Windows headers guarded against `min`/`max` macro pollution (`#define NOMINMAX` before `<Windows.h>`, as in `Application.cpp`).
- Check existing `Editor/` shortcuts (`W`/`E`/`R` gizmo modes, `X` local/world, `Z` pivot, `Ctrl+Z`/`Ctrl+Shift+Z`/`Ctrl+Y` undo/redo, `Tab`/`Shift+A` node add, `F` frame) before binding new keys.
