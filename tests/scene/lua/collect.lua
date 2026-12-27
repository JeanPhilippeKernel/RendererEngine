return {
    on_create = function(self)
        self.state.start = self:get_component("Transform").position
    end,

    on_fixed_update = function(self, dt)
        local transform = self:get_component("Transform")
        local position = transform.position
        local start = self.state.start
        if self.actions["collect.retry"] then
            transform:set_position(start.x, start.y, start.z)
            self:set_status("Pickups 0 / 3 - move A / D")
            return
        end

        local references = self.references
        local limit = start.y - 1
        local left = references.pickup_left:get_component("Transform").position
        local near = references.pickup_near:get_component("Transform").position
        local far = references.pickup_far:get_component("Transform").position
        local collected = (left.y < limit and 1 or 0)
            + (near.y < limit and 1 or 0)
            + (far.y < limit and 1 or 0)
        if collected == 3 then
            self:set_status("All pickups collected - Space to retry")
            return
        end

        local x = position.x + (self.actions["collect.move"] or 0) * 2.5 * dt
        if x < start.x - 2.2 then
            x = start.x - 2.2
        elseif x > start.x + 2.2 then
            x = start.x + 2.2
        end
        local counts = { "0 / 3", "1 / 3", "2 / 3", "3 / 3" }
        transform:set_position(x, position.y, position.z)
        self:set_status("Pickups " .. counts[collected + 1] .. " - move A / D")
    end,

    on_reload = function(self)
        self.state.start = self:get_component("Transform").position
    end,
}
