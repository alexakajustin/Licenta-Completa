# Scripting in Lua

Scripts give objects behaviour while the game plays. The language is Lua 5.4.

## The first script

1. Open **Window > Script Editor**, press **New** and save the file in `Assets/scripts`.
2. Write:

   ```lua
   local speed = 45   -- degrees per second

   function Update(dt)
       gameObject.transform:Rotate(vec3.new(0, speed * dt, 0))
   end
   ```
3. **F7** checks it, **Ctrl+S** saves it.
4. Select an object, **Add Component > Lua Script**, and drop the file on it.
5. Press **F5**.

The Script Editor completes names as you type and shows what each function does. Problems appear in the Console with their line number. Objects can be dragged from the Hierarchy into the text.

## Functions the engine calls

| Function | When |
|---|---|
| `Start()` | Once, when the game starts or the object appears |
| `Update(dt)` | Every frame. `dt` is the time since the last one, in seconds |
| `OnStop()` | When the game stops |
| `OnCollisionEnter(other, hit)`, `OnCollisionStay(other, hit)` | Touching another body |
| `OnCollisionExit(other)` | No longer touching it |
| `OnTriggerEnter(other)`, `OnTriggerStay(other)`, `OnTriggerExit(other)` | The same for colliders marked as triggers |

`gameObject` is the object the script is on. Two objects with the same script do not share variables.

## Rules worth knowing

- Methods of an object use a colon (`body:AddForce(...)`), functions of a table a dot (`Scene.Find(...)`).
- Multiply movement by `dt`, or it depends on the frame rate.
- Vectors read from objects are live: `local p = gameObject.transform.position` changes when the object moves. Use `p:Copy()` to keep a value.
- `Scene.Find` returns `nil` when there is no such object. Look things up once, in `Start`.
- What scripts create or destroy is undone when the game stops.

## Recipes

**Push a body with the keyboard.** The object needs a RigidBody and a collider.

```lua
local body

function Start()
    body = gameObject:GetRigidBody()
end

function Update(dt)
    if Input.IsKeyDown(Input.KEY_W) then
        body:AddForce(vec3.new(0, 0, -100))
    end
end
```

**A coin that disappears when touched.** Its collider is a trigger.

```lua
function OnTriggerEnter(other)
    if other:GetPlayer() then
        Audio.Play("Assets/Audio/coin.wav")
        Scene.Destroy(gameObject)
    end
end
```

**What is in front of the camera?**

```lua
function Update(dt)
    local hit = Physics.Raycast(Camera.position, Camera.forward, 50, gameObject)
    if hit then log("Looking at " .. hit.object:GetName()) end
end
```

**Share code between scripts.** Functions of `Assets/scripts/util.lua`:

```lua
local util = Script.Require("util")
```

More examples are in `Assets/scripts`: `camera_follow.lua`, `physics_test.lua`, `infinite_terrain.lua`.

# Reference

## Global tables

### BodyType

How a RigidBody moves.

- `Static: BodyType` Never moves.
- `Kinematic: BodyType` Moved by code, pushes dynamic bodies.
- `Dynamic: BodyType` Simulated by physics.

### Physics

Raycasts, shape casts, sphere overlaps and physics world settings.

- `Raycast(origin: vec3, direction: vec3, maxDistance?: number, ignore?: GameObject, includeTriggers?: boolean): RaycastHit` Casts a ray and returns the closest RaycastHit, or nil if nothing was hit.
- `RaycastAll(origin: vec3, direction: vec3, maxDistance?: number, ignore?: GameObject, includeTriggers?: boolean): RaycastHit[]` Casts a ray and returns all hits sorted from closest to furthest.
- `SphereCast(origin: vec3, radius: number, direction: vec3, maxDistance?: number, ignore?: GameObject, includeTriggers?: boolean): RaycastHit` Sweeps a sphere along 'direction' and returns the closest RaycastHit, or nil.
- `OverlapSphere(center: vec3, radius: number, ignore?: GameObject, includeTriggers?: boolean): GameObject[]` All GameObjects whose colliders overlap the sphere.
- `GetGravity(): vec3` World gravity vector (m/s^2).
- `SetGravity(gravity: vec3)` Sets the world gravity vector (m/s^2).
- `GetFixedTimestep(): number` Fixed physics step duration in seconds (default 1/60).
- `SetFixedTimestep(dt: number)` Sets the fixed physics step duration in seconds.

### Audio

2D and 3D spatial sound playback powered by miniaudio.

- `Play(path: string, volume?: number, pitch?: number): boolean` Plays a 2D one-shot sound file.
- `PlayAt(path: string, position: vec3, volume?: number, minDistance?: number, maxDistance?: number, pitch?: number): boolean` Plays a 3D spatialized one-shot sound at 'position'.
- `StopAll()` Stops all active one-shot and clip sounds.
- `SetMasterVolume(volume: number)` Sets global master volume (1.0 = 100%).
- `GetMasterVolume(): number` Current global master volume.

### LayerBlendMode

How a texture layer is blended over the ones below.

- `Normal: LayerBlendMode` Plain alpha blend using the mesh UVs.
- `Height: LayerBlendMode` Blend by world height (heightMin..heightMax).
- `Slope: LayerBlendMode` Blend by surface slope (slopeMin..slopeMax).
- `HeightSlope: LayerBlendMode` Height and slope combined (terrain).

### ResourceType

Kind of asset a Resource handle points to.

- `Invalid: ResourceType` 
- `Texture: ResourceType` 
- `Audio: ResourceType` 
- `NodeGraph: ResourceType` 
- `Model: ResourceType` 
- `GameObject: ResourceType` 
- `Unknown: ResourceType` 

### Scene

The current scene.

- `Find(name: string): GameObject` Object with this name (children included), or nil.
- `FindByID(id: number): GameObject` Object with this runtime id, or nil.
- `GetObjects(): GameObject[]` All root objects of the scene (Lua array).
- `FindLight(name: string): Light` Light with this name ("Sun"...), or nil.
- `GetLights(): Light[]` All lights (Lua array).
- `Destroy(object: GameObject)` Removes an object from the scene at the end of the frame.

### Assets

Loads project assets directly (cached), ready to assign.

- `Texture(path: string): Texture` Texture from an image file (cached).
- `Material(path: string): Material` Material from a .mat file (cached, shared by everyone who loads it).
- `Model(path: string): Model` Model from a file (cached).
- `Audio(path: string): AudioClip` Audio clip from a file (cached).
- `Exists(path: string): boolean` Whether the file exists.

### Script

Use other scripts as modules.

- `Require(name: string): script` Runs a script once in its own environment and returns its functions / variables. "util" finds Assets/**/util.lua.
- `Reload(name: string): script` Like Require, but runs the file again.

### Time

Play-mode clock, updated by the engine every frame.

- `deltaTime: number` (read only) Seconds since the previous frame (same as Update's dt).
- `time: number` (read only) Seconds since Play started.
- `frameCount: number` (read only) Frames since Play started.
- `Now(): number` Seconds since the engine started (wall clock).

### Math

Small math helpers (the standard 'math' library is available too).

- `Lerp(a, b, t): number` Linear interpolation.
- `Clamp(x, min, max): number` Clamps x to [min, max].
- `Clamp01(x): number` Clamps x to [0, 1].

### Input

Keyboard and mouse state.

- `IsKeyDown(key: number): boolean` Whether a key is held (Input.KEY_W, Input.KEY_SPACE...).
- `WasKeyPressed(key: number): boolean` Whether a key went down this frame (toggles: Input.WasKeyPressed(Input.KEY_F)).
- `IsMouseDown(button: number): boolean` Whether a mouse button is held (Input.MOUSE_LEFT...).
- `KEY_A: number` Letter key.
- `KEY_B: number` Letter key.
- `KEY_C: number` Letter key.
- `KEY_D: number` Letter key.
- `KEY_E: number` Letter key.
- `KEY_F: number` Letter key.
- `KEY_G: number` Letter key.
- `KEY_H: number` Letter key.
- `KEY_I: number` Letter key.
- `KEY_J: number` Letter key.
- `KEY_K: number` Letter key.
- `KEY_L: number` Letter key.
- `KEY_M: number` Letter key.
- `KEY_N: number` Letter key.
- `KEY_O: number` Letter key.
- `KEY_P: number` Letter key.
- `KEY_Q: number` Letter key.
- `KEY_R: number` Letter key.
- `KEY_S: number` Letter key.
- `KEY_T: number` Letter key.
- `KEY_U: number` Letter key.
- `KEY_V: number` Letter key.
- `KEY_W: number` Letter key.
- `KEY_X: number` Letter key.
- `KEY_Y: number` Letter key.
- `KEY_Z: number` Letter key.
- `KEY_0: number` Number key.
- `KEY_1: number` Number key.
- `KEY_2: number` Number key.
- `KEY_3: number` Number key.
- `KEY_4: number` Number key.
- `KEY_5: number` Number key.
- `KEY_6: number` Number key.
- `KEY_7: number` Number key.
- `KEY_8: number` Number key.
- `KEY_9: number` Number key.
- `KEY_F1: number` Function key.
- `KEY_F2: number` Function key.
- `KEY_F3: number` Function key.
- `KEY_F4: number` Function key.
- `KEY_F5: number` Function key.
- `KEY_F6: number` Function key.
- `KEY_F7: number` Function key.
- `KEY_F8: number` Function key.
- `KEY_F9: number` Function key.
- `KEY_F10: number` Function key.
- `KEY_F11: number` Function key.
- `KEY_F12: number` Function key.
- `KEY_SPACE: number` Key code.
- `KEY_ENTER: number` Key code.
- `KEY_ESCAPE: number` Key code.
- `KEY_TAB: number` Key code.
- `KEY_BACKSPACE: number` Key code.
- `KEY_LEFT_SHIFT: number` Key code.
- `KEY_LEFT_CONTROL: number` Key code.
- `KEY_LEFT_ALT: number` Key code.
- `KEY_UP: number` Key code.
- `KEY_DOWN: number` Key code.
- `KEY_LEFT: number` Key code.
- `KEY_RIGHT: number` Key code.
- `MOUSE_LEFT: number` Left mouse button.
- `MOUSE_RIGHT: number` Right mouse button.
- `MOUSE_MIDDLE: number` Middle mouse button.

### Camera

The camera being rendered (editor camera, or the player's in the Game view).

- `position: vec3` (read only) World position (updated every frame).
- `forward: vec3` (read only) View direction (updated every frame).

### Graph

Read / change parameters of the scene's node graphs (Node Editor tabs).

- `GetParam(tab: string, node: string, key: string): any` A node parameter: Graph.GetParam("Terrain", "Perlin Noise", "amplitude"). Node by title or type; tab "" searches every tab. nil if missing.
- `SetParam(tab: string, node: string, key: string, value: number): boolean` Sets a number / bool parameter (the graph does not re-run by itself).

### Terrain

Infinite terrain: chunks that continue a Perlin terrain plane seamlessly, built off the main thread.

- `ChunkSize(template: GameObject): vec2` World size of one chunk (the template plane's size).
- `BuildChunk(options: table): TerrainJob` Starts building chunk {template = plane, x = 1, z = 0, resolution = 257, amplitude, frequency, octaves, persistence, ridged, seed, offsetX, offsetZ, skirt}. Noise options = the Perlin Noise node's.
- `Pending(): number` Chunks still being built.

### World

Endless world: every Node Editor graph runs again for each chunk around the template terrain, in the background.

- `Begin(template: GameObject): any` Starts the world around this terrain (chunk 0, 0). true, or the reason it cannot.
- `Generate(x: number, z: number): WorldChunk` Starts generating chunk x, z (all graphs, on a worker thread).
- `ChunkSize(): vec2` World size of one chunk.
- `Pending(): number` Chunks queued or generating.
- `SetWorkers(count: number)` Chunks generated at the same time (threads).
- `SetRivers(on: boolean)` Rivers continue from chunk to chunk: one network for the whole world, lakes where it pools (on by default). Call before World.Begin.

### math

Lua standard math library.

- `abs(x): number` Absolute value.
- `floor(x): number` Rounds down.
- `ceil(x): number` Rounds up.
- `sqrt(x): number` Square root.
- `sin(radians): number` Sine.
- `cos(radians): number` Cosine.
- `tan(radians): number` Tangent.
- `atan(y, x): number` Arc tangent of y/x.
- `exp(x): number` e^x.
- `log(x, base?): number` Logarithm.
- `max(x, ...): number` Largest argument.
- `min(x, ...): number` Smallest argument.
- `random(m?, n?): number` Random number: [0,1), [1,m] or [m,n].
- `randomseed(x)` Seeds the generator.
- `rad(degrees): number` Degrees to radians.
- `deg(radians): number` Radians to degrees.
- `fmod(x, y): number` Remainder of x/y.
- `tointeger(x): number` Converts to integer if exact.
- `pi: number` 3.14159...
- `huge: number` Infinity.

### string

Lua standard string library (also callable as s:upper()...).

- `format(fmt, ...): string` printf-style formatting: string.format("%.2f", x).
- `len(s): number` Length.
- `sub(s, i, j?): string` Substring.
- `upper(s): string` Upper case.
- `lower(s): string` Lower case.
- `rep(s, n): string` Repeats s n times.
- `find(s, pattern, init?): number` Finds a pattern.
- `match(s, pattern): string` Captures of a pattern.
- `gmatch(s, pattern): function` Iterator over matches.
- `gsub(s, pattern, repl): string` Replaces matches.
- `byte(s, i?): number` Character code.
- `char(...): string` Characters from codes.

### table

Lua standard table library.

- `insert(t, [pos,] value)` Inserts a value.
- `remove(t, pos?): any` Removes and returns a value.
- `concat(t, sep?): string` Joins values into a string.
- `sort(t, comp?)` Sorts in place.
- `unpack(t): any` Returns all values.
- `pack(...): table` Packs arguments into a table.

### os

Lua standard os library.

- `time(): number` Current time (seconds).
- `clock(): number` CPU time used (seconds).
- `date(format?): string` Formatted date.

## Types

### vec2

2D vector (tiling, offsets, UVs). Supports + - * / and ==.

- `x: number` X component.
- `y: number` Y component.
- `Length(): number` Length of the vector.
- `Normalized(): vec2` Unit-length copy of the vector (zero stays zero).
- `Dot(other): number` Dot product.
- `Distance(other): number` Distance between two points.
- `Lerp(other, t): vec2` Linear interpolation towards 'other' (t in 0..1).
- `Copy(): vec2` An independent copy (vectors read from objects are live references).
- `new(x, y): vec2` Creates a vector (same as vec2(...)).

### vec3

3D vector (positions, rotations in degrees, scales, colors). Supports + - * / and ==.

- `x: number` X component.
- `y: number` Y component.
- `z: number` Z component.
- `r: number` Red (same as x) - light colors are vec3.
- `g: number` Green (same as y).
- `b: number` Blue (same as z).
- `Cross(other): vec3` Cross product.
- `Length(): number` Length of the vector.
- `Normalized(): vec3` Unit-length copy of the vector (zero stays zero).
- `Dot(other): number` Dot product.
- `Distance(other): number` Distance between two points.
- `Lerp(other, t): vec3` Linear interpolation towards 'other' (t in 0..1).
- `Copy(): vec3` An independent copy (vectors read from objects are live references).
- `new(x, y, z): vec3` Creates a vector (same as vec3(...)).

### vec4

4D vector, mostly RGBA colors (r g b a are aliases of x y z w).

- `x: number` X / red component.
- `y: number` Y / green component.
- `z: number` Z / blue component.
- `w: number` W / alpha component.
- `r: number` Red (same as x).
- `g: number` Green (same as y).
- `b: number` Blue (same as z).
- `a: number` Alpha (same as w).
- `Length(): number` Length of the vector.
- `Normalized(): vec4` Unit-length copy of the vector (zero stays zero).
- `Dot(other): number` Dot product.
- `Distance(other): number` Distance between two points.
- `Lerp(other, t): vec4` Linear interpolation towards 'other' (t in 0..1).
- `Copy(): vec4` An independent copy (vectors read from objects are live references).
- `new(x, y, z, w): vec4` Creates a vector (same as vec4(...)).

### Transform

Position, rotation (Euler degrees) and scale of a GameObject, relative to its parent.

- `position: vec3` Local position (live: transform.position.x = 5 moves the object; :Copy() for a snapshot).
- `rotation: vec3` Local rotation, Euler degrees (pitch, yaw, roll). Live: transform.rotation.y = transform.rotation.y + 90 * Time.deltaTime.
- `scale: vec3` Local scale (live reference).
- `GetPosition(): vec3` Returns the local position.
- `SetPosition(position: vec3)` Sets the local position.
- `GetRotation(): vec3` Returns the rotation (Euler degrees).
- `SetRotation(rotation: vec3)` Sets the rotation (Euler degrees).
- `GetScale(): vec3` Returns the local scale.
- `SetScale(scale: vec3)` Sets the local scale.
- `Translate(delta: vec3)` Moves by 'delta'.
- `Rotate(deltaDegrees: vec3)` Adds Euler angles (degrees) to the rotation.

### Component

Base of every component attached to a GameObject.

- `gameObject: GameObject` (read only) The GameObject this component is attached to.
- `name: string` (read only) Component type name ("RigidBody", "BoxCollider"...).
- `GetGameObject(): GameObject` The GameObject this component is attached to.
- `GetName(): string` Component type name.

### GameObject

An object in the scene: transform, appearance (material, texture layers), hierarchy and components.

- `name: string` Object name (as shown in the Hierarchy).
- `id: number` (read only) Unique runtime id (stable for this session).
- `visible: boolean` Whether the object is rendered.
- `GetName(): string` Object name.
- `SetName(name: string)` Renames the object.
- `GetID(): number` Unique runtime id.
- `SetVisible(visible: boolean)` Shows / hides the object.
- `GetVisible(): boolean` Whether the object is rendered.
- `transform: Transform` (read only) Position / rotation / scale.
- `position: vec3` Shortcut for transform.position (live reference).
- `rotation: vec3` Shortcut for transform.rotation, Euler degrees (live reference).
- `scale: vec3` Shortcut for transform.scale (live reference).
- `material: Material` Material used to render the object (may be shared with other objects).
- `texture: Texture` Main diffuse texture.
- `normalMap: Texture` Main normal map.
- `model: Model` (read only) Loaded model, if any.
- `SetModel(model: Model)` Replaces the model.
- `GetModel(): Model` Loaded model, if any.
- `SetTexture(texture: Texture | path: string)` Sets the main diffuse texture (object or file path).
- `GetTexture(): Texture` Main diffuse texture.
- `layers: TextureLayer[]` (read only) All texture layers (Lua array, first is layers[1]).
- `layerCount: number` (read only) Number of texture layers.
- `GetLayer(index: number): TextureLayer` Texture layer by index, 0-based like the Inspector ("Layer 0").
- `AddLayer(texturePath?: string): TextureLayer` Adds a texture layer (max 5) and returns it.
- `RemoveLayer(index: number)` Removes the texture layer at 'index' (0-based).
- `parent: GameObject` (read only) Parent object, or nil.
- `children: GameObject[]` (read only) Direct children (Lua array).
- `FindChild(name: string): GameObject` Direct child with this name, or nil.
- `GetComponent(type: string): Component` First component of this type ("RigidBody", "BoxCollider", "LuaScript"...), or nil.
- `HasComponent(type: string): boolean` Whether a component of this type is attached.
- `components: Component[]` (read only) All components (Lua array).
- `GetScript(name: string): script` Another Lua script on this object, by name ("enemy") or path: its functions and variables. nil until Play mode runs it.
- `AddRigidBody(): RigidBody` Adds a RigidBody component.
- `GetRigidBody(): RigidBody` The RigidBody component, or nil.
- `AddBoxCollider(): BoxCollider` Adds a BoxCollider component.
- `GetBoxCollider(): BoxCollider` The BoxCollider component, or nil.
- `AddCapsuleCollider(): CapsuleCollider` Adds a CapsuleCollider component.
- `GetCapsuleCollider(): CapsuleCollider` The CapsuleCollider component, or nil.
- `AddMeshCollider(): MeshCollider` Adds a MeshCollider component.
- `GetMeshCollider(): MeshCollider` The MeshCollider component, or nil.
- `AddAudioSource(clipPath?: string): AudioSource` Adds a 2D/3D AudioSource component.
- `GetAudioSource(): AudioSource` The AudioSource component, or nil.
- `GetPlayer(): Player` The Player component, or nil.

### RigidBody

Physics body (Jolt). Needs a collider on the same object. Also has everything of `Component`.

- `type: BodyType` Static / Kinematic / Dynamic.
- `mass: number` Mass in kg.
- `friction: number` Surface friction.
- `restitution: number` Bounciness (0..1).
- `lockRotation: boolean` Prevents the body from rotating.
- `velocity: vec3` Linear velocity (m/s).
- `isTrigger: boolean` (read only) True when backed by a trigger collider (sensor).
- `SetType(type: BodyType)` Static / Kinematic / Dynamic.
- `GetType(): BodyType` Current body type.
- `SetMass(mass: number)` Sets the mass.
- `GetMass(): number` Mass in kg.
- `SetFriction(friction: number)` Sets the friction.
- `SetRestitution(restitution: number)` Sets the bounciness.
- `SetLinearVelocity(velocity: vec3)` Sets the velocity (m/s).
- `GetLinearVelocity(): vec3` Current linear velocity (m/s).
- `SetLockRotation(lock: boolean)` Locks / unlocks rotation.
- `AddForce(force: vec3)` Applies a continuous force (N) this step.
- `AddImpulse(impulse: vec3)` Applies an instant impulse.

### BoxCollider

Box-shaped collision volume. Also has everything of `Component`.

- `size: vec3` Box size.
- `offset: vec3` Offset from the object's origin.
- `isTrigger: boolean` Detects overlaps without blocking.

### CapsuleCollider

Capsule-shaped collision volume (characters). Also has everything of `Component`.

- `height: number` Total height.
- `radius: number` Radius.
- `offset: vec3` Offset from the object's origin.
- `isTrigger: boolean` Detects overlaps without blocking.

### MeshCollider

Collision using the object's mesh. Also has everything of `Component`.


### Player

First-person player controller. Also has everything of `Component`.

- `moveSpeed: number` Walk speed (m/s).
- `turnSpeed: number` Mouse look sensitivity.
- `eyeHeight: number` Camera height above the feet.
- `radius: number` Capsule collision radius (m).
- `jumpForce: number` Jump impulse.
- `gravity: number` Gravity acceleration.
- `stepHeight: number` Max stair step height (m).
- `maxSlopeAngle: number` Max walkable slope angle (degrees).
- `steepClimbHeight: number` Banks steeper than maxSlopeAngle are still climbed up to this height (m).
- `sprintMultiplier: number` Speed with Shift, times moveSpeed.
- `crouchMultiplier: number` Speed while crouched, times moveSpeed.
- `crouchHeight: number` Height while crouched, of the standing height (0-1).
- `accelerationTime: number` Seconds from standing still to moveSpeed.
- `brakingTime: number` Seconds from moveSpeed to standing still.
- `airControl: number` Steering in the air, of the one on the ground (0-1).
- `cameraSmoothing: number` How much of steps, bumps and landings the camera soaks up (0-1).
- `headBob: number` Head bob while walking (0: none).
- `crouching: boolean` Crouched; standing up waits for headroom.
- `sprinting: boolean` (read only) Whether the player runs with Shift.
- `sliding: boolean` (read only) On ground too steep to stand on.
- `velocity: vec3` (read only) What the player really moves at (m/s).
- `grounded: boolean` (read only) Whether the player stands on something.
- `groundNormal: vec3` (read only) Surface normal under the player's feet.
- `verticalVelocity: number` (read only) Current vertical velocity (m/s).
- `yaw: number` (read only) Look yaw in degrees.
- `pitch: number` (read only) Look pitch in degrees.
- `forward: vec3` (read only) Look direction (with pitch).
- `controlsMovement: boolean` False: the player only looks around and carries the camera, a script moves its body (fly, vehicle).

### LuaScript

A Lua script attached to a GameObject. Also has everything of `Component`.

- `path: string` (read only) Script file path.
- `scriptName: string` (read only) File name without extension.
- `running: boolean` (read only) Whether the script has been started (Play mode).
- `env: table` (read only) The script's functions and variables (nil before Play mode).
- `Reload()` Re-runs the script file and calls its Start().

### RaycastHit

Hit details returned by Physics.Raycast / SphereCast and OnCollisionEnter / Stay.

- `object: GameObject` (read only) The GameObject that was hit (nil if destroyed).
- `point: vec3` (read only) World-space contact point.
- `normal: vec3` (read only) World-space surface normal pointing outwards from the hit surface.
- `distance: number` (read only) Distance from the cast origin (or penetration depth in collisions).
- `fraction: number` (read only) Normalized distance along the cast [0..1].
- `isTrigger: boolean` (read only) Whether the hit collider is a trigger sensor.

### AudioSource

Plays 2D or 3D spatialized sound from a GameObject. Also has everything of `Component`.

- `clip: string` Audio file path (.wav, .mp3, .ogg, .flac).
- `volume: number` Playback volume (1.0 = normal).
- `pitch: number` Playback pitch / speed multiplier (1.0 = normal).
- `minDistance: number` 3D distance within which volume stays at maximum.
- `maxDistance: number` 3D distance beyond which attenuation stops.
- `spatial: boolean` True for 3D positional sound, false for 2D.
- `loop: boolean` Whether playback repeats continuously.
- `playOnStart: boolean` Whether the clip starts automatically in Play mode.
- `isPlaying: boolean` (read only) Whether the voice is currently playing.
- `duration: number` (read only) Length of the clip in seconds.
- `Play(): boolean` Starts playback from the beginning.
- `Stop()` Stops playback and rewinds.
- `Pause()` Pauses playback at the current position.
- `Resume()` Resumes a paused voice.
- `IsPlaying(): boolean` Whether the voice is currently playing.
- `PlayOneShot(clipPath?: string, volumeScale?: number): boolean` Fires an overlapping one-shot sound from this source's position.

### Texture

A GPU texture loaded from an image file.

- `width: number` (read only) Width in pixels.
- `height: number` (read only) Height in pixels.
- `id: number` (read only) OpenGL texture id.
- `path: string` (read only) Source file.
- `GetWidth(): number` Width in pixels.
- `GetHeight(): number` Height in pixels.
- `GetTextureID(): number` OpenGL texture id.
- `GetFileLocation(): string` Source file.

### Material

Surface parameters used by a shader. Shared materials (loaded from a .mat file) change every object using them.

- `color: vec4` Base color RGBA 0..1 (live: material.color.r = 1).
- `alpha: number` Opacity (0..1).
- `specularIntensity: number` Strength of specular highlights.
- `shininess: number` Specular exponent (bigger = sharper highlights).
- `reflectivity: number` Environment reflection amount.
- `tiling: vec2` UV repeat (live reference).
- `offset: vec2` UV offset (live: material.offset.x = material.offset.x + dt scrolls).
- `path: string` (read only) The .mat file, if loaded from one.
- `SetColor(color: vec4)` Sets the base color.
- `GetFloat(name: string): number` Reads a float shader parameter ("material.shininess"...).
- `SetFloat(name: string, value: number)` Writes a float shader parameter.
- `GetInt(name: string): number` Reads an int shader parameter.
- `SetInt(name: string, value: number)` Writes an int shader parameter.
- `GetVec2(name: string): vec2` Reads a vec2 shader parameter.
- `SetVec2(name: string, value: vec2)` Writes a vec2 shader parameter.
- `GetVec3(name: string): vec3` Reads a vec3 shader parameter.
- `SetVec3(name: string, value: vec3)` Writes a vec3 shader parameter.
- `GetVec4(name: string): vec4` Reads a vec4 shader parameter.
- `SetVec4(name: string, value: vec4)` Writes a vec4 shader parameter.
- `SetTexture(name: string, path: string)` Binds a texture file to a sampler of the shader.

### TextureLayer

One surface layer of a GameObject (diffuse + normal + displacement, blended by height / slope).

- `opacity: number` Overall influence (0..1).
- `tiling: number` Texture repeat scale.
- `displacementScale: number` Displacement depth.
- `heightMin: number` Height where the layer starts to appear (Height blend).
- `heightMax: number` Height where the layer is fully visible (Height blend).
- `slopeMin: number` Slope where the layer starts (0 = flat, Slope blend).
- `slopeMax: number` Slope where the layer is fully visible (1 = vertical).
- `invert: boolean` Inverts the blend mask.
- `blendMode: LayerBlendMode` Normal / Height / Slope / HeightSlope.
- `texture: Texture` Diffuse / albedo texture.
- `normalMap: Texture` Normal map.
- `displacementMap: Texture` Height / displacement map.
- `index: number` (read only) Index in the object's layer list (0-based).
- `valid: boolean` (read only) False once the layer or its object is gone.
- `owner: GameObject` (read only) The object this layer belongs to.
- `SetTexture(path: string)` Loads (cached) and sets the diffuse texture.
- `SetNormalMap(path: string)` Loads (cached) and sets the normal map.
- `SetDisplacementMap(path: string)` Loads (cached) and sets the displacement map.

### AudioClip

A sound file.

- `Play()` Plays the clip.
- `play()` Plays the clip.
- `Stop()` Stops the clip.
- `stop()` Stops the clip.
- `GetPath(): string` Source file.
- `path: string` (read only) Source file.
- `GetName(): string` Clip name.
- `name: string` (read only) Clip name.
- `GetDuration(): number` Length in seconds.
- `duration: number` (read only) Length in seconds.

### Model

A 3D model loaded from a file.

- `GetPath(): string` Source file.
- `path: string` (read only) Source file.
- `IsReady(): boolean` Whether loading finished.
- `isReady: boolean` (read only) Whether loading finished.
- `GetMeshCount(): number` Number of meshes.
- `meshCount: number` (read only) Number of meshes.

### NodeGraph

A procedural node graph.

- `Execute()` Runs the graph on the current scene.
- `execute()` Runs the graph on the current scene.

### Resource

A lazy handle to an asset or scene object; Resolve() returns the real thing. For direct objects prefer Assets.* and Scene.Find.

- `Texture(path: string): Resource` Handle to a texture file.
- `Model(path: string): Resource` Handle to a model file.
- `Audio(path: string): Resource` Handle to an audio file.
- `NodeGraph(identifier: string): Resource` Handle to a node graph.
- `GameObject(name: string): Resource` Handle to a scene object by name.
- `FromPath(path: string): Resource` Handle typed by file extension.
- `FromScene(name: string): Resource` Handle to a scene object by name.
- `FromID(id: number): Resource` Handle to a scene object by id.
- `FromGameObject(object: GameObject): Resource` Handle to an object.
- `Get(path: string): Resource` Handle typed by file extension.
- `FindObject(name: string): Resource` Handle to a scene object by name.
- `GetType(): ResourceType` Kind of asset.
- `GetTypeName(): string` Kind of asset as text.
- `type_name(): string` Kind of asset as text.
- `GetPath(): string` Path or identifier.
- `GetIdentifier(): string` Identifier.
- `GetID(): number` Target object id (0 = by name).
- `IsValid(): boolean` Whether the target exists.
- `is_valid(): boolean` Whether the target exists.
- `Resolve(): any` The real object (Texture, Model, AudioClip, NodeGraph or GameObject).
- `resolve(): any` The real object.
- `Instantiate(position?: vec3): GameObject` Spawns the model / object into the scene.
- `instantiate(position?: vec3): GameObject` Spawns the model / object into the scene.
- `type: string` (read only) Kind of asset as text.
- `path: string` (read only) Path or identifier.
- `identifier: string` (read only) Identifier.
- `isValid: boolean` (read only) Whether the target exists.
- `valid: boolean` (read only) Whether the target exists.

### Light

A light of the scene: directional (sun), point or spot.

- `name: string` Light name (as in the Hierarchy).
- `type: string` (read only) Directional, Point or Spot.
- `color: vec3` Light color RGB 0..1 (live: light.color.r = 1).
- `position: vec3` Point / spot light position (live; nil for directional lights).
- `direction: vec3` Directional / spot direction (live; for the sun prefer pitch / yaw).
- `ambientIntensity: number` Ambient contribution.
- `diffuseIntensity: number` Direct light strength.
- `constant: number` Attenuation constant term (point / spot).
- `linear: number` Attenuation linear term (point / spot).
- `exponent: number` Attenuation quadratic term (point / spot).
- `edge: number` Spot cone edge (spot only).
- `pitch: number` Sun elevation in degrees (directional only; updates the direction).
- `yaw: number` Sun heading in degrees (directional only; updates the direction).

### TerrainJob

A terrain chunk being generated on a worker thread.

- `ready: boolean` (read only) The mesh is built: call Spawn.
- `x: number` (read only) Chunk column.
- `z: number` (read only) Chunk row.
- `Spawn(name: string, collider?: boolean): GameObject` Creates the chunk object (added at the end of the frame; static mesh collider unless collider = false).
- `Cancel()` Drops the job.

### WorldChunk

One chunk of the endless world: generated in the background, then spawned / unloaded.

- `x: number` (read only) Chunk column (0, 0 = the original terrain).
- `z: number` (read only) Chunk row.
- `state: string` (read only) queued, running, ready, spawned, failed, cancelled or gone.
- `ready: boolean` (read only) Generated: call Spawn.
- `spawned: boolean` (read only) In the scene.
- `failed: boolean` (read only) Generation failed (see status).
- `progress: number` (read only) Generation progress 0..1.
- `status: string` (read only) What is being generated now, or the error.
- `seconds: number` (read only) Generation time so far.
- `terrain: GameObject` (read only) The chunk's terrain once spawned.
- `Spawn()` Moves the generated chunk into the scene (end of frame).
- `Unload()` Removes the chunk (or stops generating it).
- `Cancel()` Stops generating it.
