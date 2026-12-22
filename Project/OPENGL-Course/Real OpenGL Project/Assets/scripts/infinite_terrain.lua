-- infinite_terrain.lua
-- Endless world: the scene's whole procedural pipeline (every Node Editor tab: terrain, river,
-- erosion, forests, undergrowth, rocks, grass) runs again for every chunk around the player.
-- Attach it to the terrain plane (Ultimate Scene: "Plane") and press Play.
--
-- Chunks are generated in the background (a few seconds each), closest to the camera first and
-- ahead of where it is heading.
--
-- Rivers continue from chunk to chunk: the engine traces one river network for the whole world
-- (springs, lakes where the water pools, the water running on from their outlets) and carves it
-- into every chunk, so both sides of a border get the same river. The original plane (chunk 0, 0)
-- is regenerated with that network while Play runs and comes back on Stop.
-- World.SetRivers(false) before World.Begin keeps each chunk's own River node instead.

local radius     = 1      -- chunks kept around the camera in each direction (1 = 3 x 3)
local keepRadius = 2      -- chunks are unloaded only beyond this (no churn at borders)
local workers    = 3      -- chunks generated at the same time

local chunks = {}         -- "x,z" -> WorldChunk (the original plane is not in here)
local lastPos, heading
local reportAt = 0

local function key(x, z) return x .. "," .. z end

local function cameraChunk()
    local size = World.ChunkSize()
    local origin = gameObject.transform.position
    local cam = Camera.position
    return math.floor((cam.x - origin.x) / size.x + 0.5),
           math.floor((cam.z - origin.z) / size.y + 0.5)
end

function Start()
    local ok = World.Begin(gameObject)
    if ok ~= true then
        log("Endless world disabled: " .. tostring(ok))
        return
    end
    World.SetWorkers(workers)
    local size = World.ChunkSize()
    log("Endless world: chunks of " .. size.x .. " x " .. size.y .. " m around " .. gameObject.name)
end

function Update(dt)
    if World.ChunkSize().x <= 0 then return end
    local cx, cz = cameraChunk()

    -- Where the camera is heading: chunks in front come first
    local cam = Camera.position:Copy()
    if lastPos then
        local d = cam - lastPos
        if d:Length() > 0.5 then heading = d:Normalized() end
    end
    lastPos = cam

    -- 1. Generated chunks enter the scene (one per frame)
    for k, chunk in pairs(chunks) do
        if chunk.ready then
            chunk:Spawn()
            break
        elseif chunk.failed then
            log("Chunk " .. k .. " failed: " .. chunk.status)
            chunks[k] = nil
        end
    end

    -- 2. Missing chunks around the camera, ordered by distance (and heading)
    local wanted = {}
    for x = cx - radius, cx + radius do
        for z = cz - radius, cz + radius do
            if not (x == 0 and z == 0) and not chunks[key(x, z)] then
                local dx, dz = x - cx, z - cz
                local score = dx * dx + dz * dz
                if heading then score = score - 0.5 * (dx * heading.x + dz * heading.z) end
                table.insert(wanted, { x = x, z = z, score = score })
            end
        end
    end
    table.sort(wanted, function(a, b) return a.score < b.score end)
    for _, w in ipairs(wanted) do
        chunks[key(w.x, w.z)] = World.Generate(w.x, w.z)
    end

    -- 3. Far chunks go (generating ones stop)
    for k, chunk in pairs(chunks) do
        local x, z = k:match("(-?%d+),(-?%d+)")
        x, z = tonumber(x), tonumber(z)
        if math.abs(x - cx) > keepRadius or math.abs(z - cz) > keepRadius then
            chunk:Unload()
            chunks[k] = nil
        end
    end

    -- 4. Progress in the console every few seconds
    if Time.time > reportAt then
        reportAt = Time.time + 10
        for k, chunk in pairs(chunks) do
            if chunk.state == "running" then
                log(string.format("Chunk %s: %d%% %s (%.0f s)", k, chunk.progress * 100, chunk.status, chunk.seconds))
            end
        end
    end
end
