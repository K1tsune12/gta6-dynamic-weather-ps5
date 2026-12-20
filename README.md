# GTA VI Rain Fix for PS5

A small payload for **GTA VI on a jailbroken PS5** that brings the rain back, and can optionally
make the in-game sky match the real weather outside your window.

- **Rain fix (always on).** In the current build, most rainy weather types point at presets with
  no rain at all: the sky goes dark, a few drops fall and that is it. The payload points them back
  at the game's own rainy presets, so rain, showers and thunderstorms actually pour again.
- **Real weather (optional).** Write the name of your city, and the payload asks
  [Open-Meteo](https://open-meteo.com/) (free, no account, no key) what the sky looks like there
  right now. Sun, clouds, fog, drizzle, rain or a thunderstorm in that city means the same in
  Leonida.

It only touches the game's memory while it runs. No game file is changed, and if the game's code
is not the exact version it knows, it writes nothing at all.

## Requirements

| | |
| --- | --- |
| Game | GTA VI **01.002.002** (PPSA38500) |
| Console | A jailbroken PS5 with an ELF loader (tested on firmware 13.60 with kstuff) |
| Also running | [ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG), see below |

### Why ps5debug-NG is needed

The payload reads the game's memory on its own, but the system refuses its writes into the game
(`mdbg_copyin` returns EPERM even with the debugger's authid and every capability). ps5debug-NG
runs inside a system process that is allowed to write, so the payload hands each write to it over
`127.0.0.1:744`. Without ps5debug-NG the payload keeps running and says so in its log:

```
writing to the game failed 200 times (errno 1): real weather needs ps5debug running
```

As soon as ps5debug-NG is up, the next write works and the log says
`writing to the game works again`. Load order does not matter.

## Install

1. Download `gta6-rain-fix.elf` from the [latest release](../../releases/latest).
2. Send it to your ELF loader like any other payload, for example with an autoloader, a payload
   manager, or `nc <ps5-ip> 9021 < gta6-rain-fix.elf`.
3. Load ps5debug-NG too, if it is not already in your autoloader.

The payload stays in the background and waits for the game, so it can start at boot, before or
after GTA VI. A second copy notices the first one and exits.

## Real weather

Real weather is **off** by default. On the first run the payload writes its settings file to
`/data/gta6-rain-fix.ini`. Edit it over FTP:

```ini
# real_weather = 1 shows the current weather of the place below in the game
real_weather = 1

# The place to follow: a city name, in any language, accents are fine.
# Add a two-letter country code when the name exists in more than one country.
city = Curitiba
country = BR

# Or the coordinates in decimal degrees (used when city is empty):
# latitude = -25.43
# longitude = -49.27

# How often to ask for the weather, in minutes (5 to 180)
refresh_minutes = 15
```

The file is read every 5 seconds, so you can switch it on and off, or move to another city, with
the game open.

- **`city`** is looked up once with Open-Meteo's free
  [geocoding](https://open-meteo.com/en/docs/geocoding-api), and the log shows what was found, for
  example `city: Curitiba, Paraná, Brazil (-25.4278, -49.2731)`. If it picked the wrong one, add
  `country` with the two-letter code (`US`, `GB`, `BR`, `JP`...).
- **`latitude` / `longitude`** are for a spot that is not a city, or for when you would rather not
  look anything up. Right-click the place in Google Maps or OpenStreetMap to copy them.

### How the weather maps to the game

| Open-Meteo (WMO) code | Real sky | In the game |
| --- | --- | --- |
| 0, 1 | Clear, mainly clear | Sunny |
| 2 | Partly cloudy | Clouds |
| 3 | Overcast | Overcast |
| 45, 48 | Fog | Fog |
| 51 to 57 | Drizzle | Drizzle |
| 61, 80 | Light rain, light showers | Shower |
| 63, 66, 81 | Rain, freezing rain, showers | Rain |
| 71 to 77, 85, 86 | Snow | Rain (Leonida has no snow) |
| 65, 67, 82 | Heavy rain | Heavy rain |
| 95, 96, 99 | Thunderstorm | Thunderstorm |

Good to know:

- The change is instant, not a slow blend, and it also applies during missions.
- Only the weather follows the real world. The time of day is still the game's own.
- If the weather service cannot be reached for two hours, the game's own weather comes back.
- Turning real weather off puts every weather type back the way the game had it. The originals
  are also saved to `/data/gta6-rain-fix.snap`, so a restarted payload can still restore them.

## Files on the PS5

| Path | What it is |
| --- | --- |
| `/data/gta6-rain-fix.ini` | Settings (created on the first run) |
| `/data/gta6-rain-fix.log` | What the payload did and when |
| `/data/gta6-rain-fix.snap` | The original weather types while real weather is shown |

A typical log:

```
GTA VI rain fix v1.3 started
real weather on (every 15 min)
city: Curitiba, Paraná, Brazil (-25.4278, -49.2731)
real weather: code 0 (sun)
game process 106
showing real weather: sun (200 fields)
```

## Building

With the [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk):

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
make test PS5_HOST=192.168.1.50   # optional: send it to the console's ELF loader
```

On Windows without `make`, `build.sh` (Git Bash) does the same with the SDK and llvm-mingw:
`PS5_PAYLOAD_SDK=/c/ps5-payload-sdk LLVM_BIN=/c/llvm-mingw/bin sh build.sh`.

## How it works

The game keeps a table of 168 weather types. Records 0 to 16 are the base looks (sunny, clouds,
fog, rain, thunderstorm and so on); every record from 17 on is a regional type that points at a
preset (the look, with its rain amount) and a particle set.

| What | Address / offset (01.002.002) |
| --- | --- |
| Type count (u32) | `0x0db96a00` |
| Pointer to the type records | `0x0db96a38` |
| Record size | `0x38` |
| Particles hash (u32) | record `+0x0c` |
| Preset pointer | record `+0x28` (preset `+0x18` is the rain amount) |
| Pointer to the kind's name hash | record `+0x30` |
| Code check | 7 bytes at `0x018f27bb`: `48 8b 05 76 42 2a 0c` |

Base types: 1 sunny, 2 misty, 3 fog, 4 clouds, 5 overcast, 7 drizzle, 8 rain, 9 dry thunder,
10 thunderstorm, 11 hurricane, 12 shower, 14 sandstorm.

- **Rain fix:** every regional type whose kind is rainy (rain, heavy rain, shower, drizzle,
  thunderstorm, tropical storm, thunder) but whose preset has zero rain is pointed at the matching
  base preset. Thunder types with no particles get the storm particles.
- **Real weather:** every regional type is pointed at the base preset and particles of the real
  sky, so whichever type the game picks next looks the same.

The PS5 addresses are the PC 1.0.2.1 ones plus `0x3050b80`.

## Credits

- [KetcappDev/Larp-Universal-Rain-Fix](https://github.com/KetcappDev/Larp-Universal-Rain-Fix)
  (MIT): the rain fix idea and logic, ported here to the PS5.
- [sov87/larp-weather-fix](https://github.com/sov87/larp-weather-fix) (GPL-3.0): the PC weather
  globals that led to the PS5 addresses.
- [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) (GPL-3.0): the payload SDK.
- [Pharaoh2k/ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG): the memory writes.
- [Open-Meteo](https://open-meteo.com/): the free weather data and city search
  ([CC BY 4.0](https://open-meteo.com/en/licence)).

## License

[GPL-3.0](LICENSE). The rain fix logic comes from Larp-Universal-Rain-Fix, under the MIT License:
Copyright (c) 2026 Larp-Universal-Rain-Fix contributors.

This is a fan project, not affiliated with Rockstar Games, Take-Two or Sony. Use it on a console
and a game you own.
