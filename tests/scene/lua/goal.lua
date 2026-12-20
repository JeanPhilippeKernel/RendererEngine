local speed = 3.0
local travel = 1.5
local start
local won = false

return { function(dt, self, actions, tracked, bindings)
    start = start or self
    local move = bindings["sample.move_x"]
    local retry = bindings["sample.retry"]
    local prompt = "Move " .. move[1] .. " / " .. move[2] .. " to reach the goal"
    local victory = "Goal reached - press " .. retry .. " to retry"
    if actions["sample.retry"] then
        won = false
        return start.x, start.y, start.z, prompt
    end
    if won then
        return nil, nil, nil, victory
    end

    local x = self.x + speed * (actions["sample.move_x"] or 0) * dt
    local goal = tracked.goal.x
    if x >= goal then
        won = true
        return goal, self.y, self.z, victory
    end
    if x < start.x - travel then
        x = start.x - travel
    elseif x > start.x + travel then
        x = start.x + travel
    end
    return x, self.y, self.z, prompt
end }
