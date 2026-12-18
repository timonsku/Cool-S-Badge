-- Every event of the accelerometer. The colour shows which side faces up,
-- a tap flashes white, a double tap sends a rainbow down the S, jolts
-- sparkle, the badge dims when it lies still and glows red while falling.
-- Needs the accelerometer of a rev2 badge.

local colors = {
  top = BLUE, bottom = RED, left = GREEN, right = YELLOW, front = PURPLE, back = CYAN,
}
local base = BLUE      -- from the side facing up
local level = 1        -- dimmed while still
local target = 1
local flash = 0        -- from a tap
local rainbow = -1     -- how far the double tap rainbow got, -1 when there is none
local falling = 0      -- red after a fall

function motion(event, detail)
  if event == 'orientation' then
    base = colors[detail]
  elseif event == 'tap' then
    flash = 1
  elseif event == 'double_tap' then
    rainbow = 0
  elseif event == 'jolt' then
    led.set(math.random(led.count), WHITE)
  elseif event == 'still' then
    target = 0.15
  elseif event == 'moving' then
    target = 1
  elseif event == 'freefall' then
    falling = 1
  end
end

function frame(t, dt)
  if not accel() then
    led.fill(dim(RED, wave(t) * 0.3))   -- no accelerometer, as on rev1
    return
  end

  level = level + (target - level) * clamp(dt * 2)
  led.fade(0.85)   -- what was drawn before fades, so sparkles leave a trail
  for i = 1, led.count do
    local color = dim(base, level * 0.5)
    if rainbow >= 0 then
      -- a band of colour moving down the S in a second
      local d = math.abs(led.y[i] - rainbow)
      color = mix(color, hsv(led.y[i]), clamp(1 - d * 4))
    end
    color = mix(color, WHITE, flash)
    color = mix(color, RED, falling)
    -- keep the brighter of the faded picture and the new colour
    local r1, g1, b1 = split(led.get(i))
    local r2, g2, b2 = split(color)
    led.set(i, math.max(r1, r2), math.max(g1, g2), math.max(b1, b2))
  end

  flash = flash * 0.8
  falling = math.max(falling - dt, 0)
  if rainbow >= 0 then
    rainbow = rainbow + dt * 1.3
    if rainbow > 1.3 then rainbow = -1 end
  end
end
