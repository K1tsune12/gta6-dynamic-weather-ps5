# Changelog

## Unreleased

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
