return function(dt)
    if dt < 0 then
        while true do end
    end
    return dt > 0 and 2.0 or 0.0
end
