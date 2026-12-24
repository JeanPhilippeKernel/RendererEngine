return {
    on_fixed_update = function(self, dt)
        if dt < 0 then
            while true do end
        end
        local transform = self:get_component("Transform")
        local position = transform.position
        transform:set_position(position.x + (dt > 0 and 2.0 or 0.0), position.y, position.z)
    end,
}
