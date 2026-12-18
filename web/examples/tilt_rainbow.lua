-- Rainbow stripes at 45 degrees that roll downhill. Tilt the badge and the
-- colours scroll along x and y with the acceleration. Needs the accelerometer
-- of a rev2 badge.

local stripes = 1.5   -- how many rainbows fit across the badge
local speed = 0.5     -- how far the colours scroll per second at 1 g

-- how far the rainbow has scrolled along led.x and led.y
local ox, oy = 0, 0

function frame(t, dt)
  local x, y = accel()
  if not x then
    led.fill(dim(RED, wave(t) * 0.3))   -- no accelerometer, as on rev1
    return
  end

  -- accel() points away from the ground, so downhill is the other way.
  -- Its y points up and led.y down, so y keeps its sign.
  ox = ox - x * speed * dt
  oy = oy + y * speed * dt

  for i = 1, led.count do
    -- x + y is the same along each 45 degree stripe
    led.set(i, hsv(((led.x[i] - ox) + (led.y[i] - oy)) * stripes / 2))
  end
end
