local speed = 3.0
local travel = 1.5
local start_x
local won = false

return function(dt, local_x, move_x, reset_pressed, goal_x, actions)
    if actions then
        move_x = actions["sample.move_x"] or 0.0
        reset_pressed = actions["sample.retry"] == true
    end
    start_x = start_x or local_x
    if reset_pressed then
        won = false
        if goal_x then
            return start_x - local_x, false
        end
        return start_x - local_x
    end
    if won then
        return 0.0, true
    end
    local next_x = local_x + speed * move_x * dt
    if next_x < start_x - travel then
        next_x = start_x - travel
    elseif next_x > start_x + travel then
        next_x = start_x + travel
    end
    if goal_x then
        if next_x >= goal_x then
            won = true
            return goal_x - local_x, true
        end
        return next_x - local_x, false
    end
    return next_x - local_x
end
