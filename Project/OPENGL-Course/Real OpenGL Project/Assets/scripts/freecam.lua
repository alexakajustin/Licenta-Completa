-- freecam.lua
-- F toggles flying: the player leaves physics behind (no gravity, no collisions) and flies where
-- it looks. Attach it to the object with the Player component and press Play (Game view).
--
--   W / S          forward / back (where you look, up and down too)
--   A / D          left / right
--   E / Space      up        Q / Left Ctrl   down
--   Left Shift     fast      Left Alt        slow

local speed    = 30     -- m/s
local fastMul  = 6      -- with Shift
local slowMul  = 0.2    -- with Alt

local flying = false
local player, body

local function setFlying(on)
    player = player or gameObject:GetPlayer()
    body = gameObject:GetRigidBody()          -- the Player creates it on its first frame
    if not player or not body then
        log("freecam: needs a Player component (and its first frame in the Game view)")
        return
    end
    flying = on
    player.controlsMovement = not on
    if on then
        body.type = BodyType.Kinematic        -- moved only by its velocity: through everything
    else
        body.type = BodyType.Dynamic          -- falls back down where it is
    end
    body:SetLinearVelocity(vec3(0, 0, 0))
    log(on and "freecam: flying (F to land)" or "freecam: walking")
end

function Start()
    player = gameObject:GetPlayer()
    if not player then log("freecam: no Player component on " .. gameObject.name) end
end

function Update(dt)
    if Input.WasKeyPressed(Input.KEY_F) then setFlying(not flying) end
    if not flying or not body then return end

    local forward = player.forward
    local right = forward:Cross(vec3(0, 1, 0)):Normalized()
    local move = vec3(0, 0, 0)
    if Input.IsKeyDown(Input.KEY_W) then move = move + forward end
    if Input.IsKeyDown(Input.KEY_S) then move = move - forward end
    if Input.IsKeyDown(Input.KEY_D) then move = move + right end
    if Input.IsKeyDown(Input.KEY_A) then move = move - right end
    if Input.IsKeyDown(Input.KEY_E) or Input.IsKeyDown(Input.KEY_SPACE) then move = move + vec3(0, 1, 0) end
    if Input.IsKeyDown(Input.KEY_Q) or Input.IsKeyDown(Input.KEY_LEFT_CONTROL) then move = move - vec3(0, 1, 0) end

    local s = speed
    if Input.IsKeyDown(Input.KEY_LEFT_SHIFT) then s = s * fastMul end
    if Input.IsKeyDown(Input.KEY_LEFT_ALT) then s = s * slowMul end
    if move:Length() > 0.001 then move = move:Normalized() * s end
    body:SetLinearVelocity(move)
end

function OnStop()
    -- The next Play starts on foot
    if flying then setFlying(false) end
end
