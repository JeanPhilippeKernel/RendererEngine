return {
    on_create = function(self)
        self.state.start_x = self:get_component("Transform").position.x
        self.state.won = false
    end,

    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local position = transform.position
        local start_x = self.state.start_x
        if self.actions["sample.retry"] then
            self.state.won = false
            transform:set_position(start_x, position.y, position.z)
            return
        end
        if self.state.won then
            return
        end
        local x = position.x + 3.0 * (self.actions["sample.move_x"] or 0.0) * dt
        if x < start_x - 1.5 then
            x = start_x - 1.5
        elseif x > start_x + 1.5 then
            x = start_x + 1.5
        end
        transform:set_position(x, position.y, position.z)
    end,

    on_reload = function(self)
        self.state.start_x = self:get_component("Transform").position.x
        self.state.won = false
    end,
}
