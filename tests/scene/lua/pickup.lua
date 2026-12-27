return {
    on_create = function(self)
        self.state.start = self:get_component("Transform").position
        self.state.collected = false
    end,

    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local start = self.state.start
        if self.actions["collect.retry"] then
            self.state.collected = false
            transform:set_position(start.x, start.y, start.z)
            return
        end

        local player = self.references.player:get_component("Transform").position
        local dx = player.x - start.x
        local dz = player.z - start.z
        local radius = self.fields.pickup_radius
        if not self.state.collected and dx * dx + dz * dz <= radius * radius then
            self.state.collected = true
            -- Hide the prototype pickup under the floor until visibility is exposed.
            transform:set_position(start.x, player.y - 30, start.z)
        end
    end,

    on_reload = function(self)
        self.state.start = self:get_component("Transform").position
        self.state.collected = false
    end,
}
