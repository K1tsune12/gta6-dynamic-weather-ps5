# Changelog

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
