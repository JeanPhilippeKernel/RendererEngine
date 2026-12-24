return {
    on_create = function(self)
        self.state.start = self:get_component("Transform").position
        self.state.won = false
    end,

    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local position = transform.position
        local start = self.state.start
        local move = self.bindings["sample.move_x"]
        local retry = self.bindings["sample.retry"]
        local prompt = "Move " .. move[1] .. " / " .. move[2] .. " to reach the goal"
        local victory = "Goal reached - press " .. retry .. " to retry"
        if self.actions["sample.retry"] then
            self.state.won = false
            transform:set_position(start.x, start.y, start.z)
            self:set_status(prompt)
            return
        end
        if self.state.won then
            self:set_status(victory)
            return
        end

        local x = position.x + 3.0 * (self.actions["sample.move_x"] or 0) * dt
        local goal = self.references.goal:get_component("Transform").position.x
        if x >= goal then
            self.state.won = true
            transform:set_position(goal, position.y, position.z)
            self:set_status(victory)
            return
        end
        if x < start.x - 1.5 then
            x = start.x - 1.5
        elseif x > start.x + 1.5 then
            x = start.x + 1.5
        end
        transform:set_position(x, position.y, position.z)
        self:set_status(prompt)
    end,

    on_reload = function(self)
        self.state.start = self:get_component("Transform").position
        self.state.won = false
    end,
}
