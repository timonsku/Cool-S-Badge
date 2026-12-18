-- A sound meter using the accelerometer, adjust to min max seen over time

local floor             -- the level with nothing playing, in mg
local peak = 0          -- the loudest lately above the floor, fades slowly
local shown = 0         -- the meter, rises at once and falls slowly
local loudest, next_print = 0, 1

local function round(x) return math.floor(x * 100 + 0.5) / 100 end

function frame(t, dt)
  local mg = sound()
  if not mg then                       -- rev1 has no accelerometer
    led.fill(dim(RED, wave(t) * 0.3))
    return
  end
  if t < 0.5 then return end           -- the first samples settle

  -- the floor drops at once and creeps up over half a minute
  if not floor or mg < floor then floor = mg
  else floor = floor + (mg - floor) * dt / 30 end

  local signal = math.max(0, mg - floor * 1.3)
  peak = math.max(signal, peak * (1 - dt / 4), 0.5)
  shown = math.max(signal / peak, shown - dt * 2)
  loudest = math.max(loudest, mg)

  for i = 1, led.count do
    local height = 1 - led.y[i]        -- 0 at the bottom, 1 at the top
    if height < shown then
      led.set(i, hsv(0.33 - height * 0.33))
    else
      led.set(i, dim(BLUE, 0.05))
    end
  end

  if t >= next_print then
    print('sound: quiet ' .. round(floor) .. ' mg, loudest ' .. round(loudest) .. ' mg')
    loudest, next_print = 0, next_print + 1
  end
end
