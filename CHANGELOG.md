# Changelog

## 1.6

- Smooth changes without waiting: the weather on screen now blends into a new look right away,
  through the game's own timed weather change (the one missions use). 1.5 waited for the game's
  next weather change and, after 10 minutes, switched with a jump; that jump is gone.
- `transition_seconds` (5 to 600, default 30) sets how long the blend takes.
- The blend also works while the game is in the middle of a weather change of its own (those take
  many minutes), and loading the payload with the game open blends instead of switching at once.

## 1.5

- Rain under a rainy sky: 40 rainy types (every rain, heavy rain, thunder and thunderstorm type,
  and many showers) carried a clear sky modifier (high pressure or clear), so it rained under a
  sunny sky. Their modifier is now taken off, like the rainy base types have it.
- Smooth changes: with `real` or a chosen look, the two weather types on screen wait for the
  game's own next weather change, so the new look blends in instead of popping in. After 10
  minutes without a change they switch anyway. Going back to `game` works the same way.
- The types on screen are also left alone by the rain fix until the game moves on, so loading the
  payload mid-game does not change the sky at once.
- `weather = hurricane`: the game's own hurricane preset with storm particles. Real weather never
  picks it, since no WMO code means a hurricane.

## 1.4

- New name: GTA VI Dynamic Weather (it was "GTA VI rain fix"). The payload, settings, log and
  saved originals are now `gta6-dynamic-weather.*`.
- `weather =` picks the weather: `game` (default), `real`, or one look all the time (`sun`,
  `clouds`, `overcast`, `fog`, `drizzle`, `light rain`, `rain`, `heavy rain`, `thunderstorm`).
  `real_weather = 1` from older settings still means `real`.

## 1.3

- Real weather can follow a city by name (`city`, optional `country`), looked up with Open-Meteo's
  geocoding. Latitude and longitude still work.
- The log names the place that was found, and says when no place is set.

## 1.2

- Writes into the game go through ps5debug-NG when the system refuses them (EPERM). Up to 1.1 every
  write failed without a word and the log said "0 fields".
- Failed writes are logged, and so is the first write that works again.

## 1.1

- Real weather from Open-Meteo, off by default, switched in `/data/gta6-rain-fix.ini`.

## 1.0

- Rain fix: rainy weather types rain again and thunder types get rain particles.
