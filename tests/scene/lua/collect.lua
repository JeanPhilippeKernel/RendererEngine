local start
local counts = { "0 / 3", "1 / 3", "2 / 3", "3 / 3" }

return { function(dt, self, actions, pickups)
    start = start or self
    if actions["collect.retry"] then
        return start.x, start.y, start.z, "Pickups 0 / 3 - move A / D"
    end

    local limit = start.y - 1
    local collected = (pickups.pickup_left.y < limit and 1 or 0)
        + (pickups.pickup_near.y < limit and 1 or 0)
        + (pickups.pickup_far.y < limit and 1 or 0)
    if collected == 3 then
        return nil, nil, nil, "All pickups collected - Space to retry"
    end

    local x = self.x + (actions["collect.move"] or 0) * 2.5 * dt
    if x < start.x - 2.2 then
        x = start.x - 2.2
    elseif x > start.x + 2.2 then
        x = start.x + 2.2
    end
    return x, self.y, self.z, "Pickups " .. counts[collected + 1] .. " - move A / D"
end }
