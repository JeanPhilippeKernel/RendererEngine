local start
local collected = false

return { function(_, self, actions, tracked, _, settings)
    start = start or self
    if actions["collect.retry"] then
        collected = false
        return start.x, start.y, start.z
    end

    local player = tracked.player
    local dx = player.x - start.x
    local dz = player.z - start.z
    local radius = settings.pickup_radius
    if not collected and dx * dx + dz * dz <= radius * radius then
        collected = true
        -- Move this prototype pickup under the floor. A render visibility API
        -- is outside the attached-position contract.
        return start.x, player.y - 30, start.z
    end
end }
