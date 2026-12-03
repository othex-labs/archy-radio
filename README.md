# Archy Radio

<p align="center"><img src="docs/screen-player.png" width="480" alt="Archy Radio's now playing screen"></p>

A Wi-Fi internet radio for the **M5Stack Cardputer ADV** (it also runs on the original Cardputer). Install it from [M5Launcher](https://github.com/bmorcelli/Launcher) like any other app.

- **Your own station list** on the SD card, with 1-9 to jump straight to a favorite
- **Top charts by genre:** the most played stations for pop, dance, news, jazz, classical and 20 more, live from the free [radio-browser.info](https://www.radio-browser.info) directory; press `s` to save one to your list
- **Plays almost anything:** MP3 and AAC/AAC+ streams over http or https, `.m3u` / `.pls` playlist links, and HLS (`.m3u8`) streams such as BBC and Al Jazeera
- **"Now playing"** song titles from the stream
- **Wi-Fi setup on the device:** pick your network and type its password once; it's remembered (up to five networks)
- **Big, easy-to-read text:** soft gray on near-black with teal highlights
- **Battery gauge** next to the volume, brightness keys, and a screen-off mode that keeps the music playing
- **Web remote:** open the radio's address on your phone or computer to skip stations, set the volume, edit your station list, search for stations by name, browse the charts, control the screen and reboot the radio; an optional PIN keeps it yours

## Screens

| | |
| --- | --- |
| ![Now playing](docs/screen-player.png) | ![My stations](docs/screen-my-stations.png) |
| Now playing: station, song title, battery, volume, codec and buffer | My stations, your own list from the SD card |
| ![Browse genres](docs/screen-browse.png) | ![Top USA chart](docs/screen-chart.png) |
| Browse: top charts by genre, USA or worldwide | A chart; `s` saves the station that's playing |
| ![Help screen](docs/screen-help.png) | |
| Help (`h`): the keys, with the web remote's address at the top | |

## Web remote

Once the radio is on Wi-Fi it serves its own remote control page. Its address shows on the screen when it connects and at the top of the help screen (`h`); `http://archyradio.local` works too on most phones and computers. The page comes from the radio itself, so it works on a home network with no internet.

| | | | |
| --- | --- | --- | --- |
| ![Now playing on the web remote](docs/web-now.png) | ![Editing My stations on the web remote](docs/web-stations.png) | ![Searching stations on the web remote](docs/web-browse.png) | ![Web remote settings](docs/web-settings.png) |
| Now playing, skip and volume | Edit, reorder, add or remove stations; download or upload the list | Search by name (the 10 most played matches) or load a genre chart: tap to play, Save to keep | Brightness, screen off, battery, Wi-Fi and reboot |

- **Your list stays safe:** saving from the page writes the new list next to the old one first and keeps the old one as `station_list.txt.bak`.
- **Passwords stay on the radio:** Wi-Fi networks are added on the radio itself (`w`); the page only shows their names and can forget one.
- **PIN:** press `k` on the radio to set a PIN of up to 8 digits (leave it empty for none). The page asks for it once and remembers it; five wrong tries lock it for 30 seconds.

## Install

1. Download `ArchyRadio.bin` from the [latest release](../../releases/latest).
2. Copy it to your SD card (for example into `/firmware`).
3. In M5Launcher, choose **SD**, pick `ArchyRadio.bin` and install it.

Without Launcher: `ArchyRadio-merged.bin` in the same release is the full flash image for M5Burner or esptool (`esptool.py --chip esp32s3 write_flash 0x0 ArchyRadio-merged.bin`). It replaces whatever is on the device.

On first start, pick your Wi-Fi network and type its password. After that it connects by itself and plays your last station.

## Keys

| Key | What it does |
| --- | --- |
| `,` `/` | previous / next station |
| `;` `.` | volume up / down (and up / down in lists) |
| `Enter` | My stations (in a list: play) |
| `1`-`9` | play My station 1-9 |
| `b` | browse genres (in the genre list, `u` switches between USA only and all countries) |
| `s` | save the chart station that's playing to My stations |
| `m` | mute |
| `r` | reconnect |
| `w` | Wi-Fi networks |
| `[` `]` | screen brightness down / up (remembered) |
| `o` | screen off; the radio keeps playing and any key turns the screen back on |
| `k` | PIN for the web remote (empty = no PIN) |
| `h` | help, with the web remote's address at the top |
| `` ` `` (Esc) | back |

On the Wi-Fi password screen every key types; `Del` erases, `Tab` cancels and `Enter` joins. The PIN screen takes digits; `Enter` saves and `` ` `` cancels.

## Your station list

The list lives in `/station_list.txt` on the SD card, one station per line:

```
# lines starting with # are skipped
Classic Vinyl HD,https://icecast.walmradio.com:8443/classic
Radio Paradise,https://stream.radioparadise.com/mp3-192
```

The file is created the first time the radio runs, with a starter list of listener-supported stations that publish their stream links for any player (Radio Paradise, SomaFM, KEXP and others). Edit it on a computer, from the web remote, or save stations from the genre charts with `s`.

## Build it yourself

You need [PlatformIO](https://platformio.org).

```
pio run
```

The app image is `.pio/build/cardputer/firmware.bin`. Copy it to the SD card and install it from M5Launcher.

### Notes

- **Memory:** the Cardputer has no PSRAM, so the stream buffer, the decoder memory and the screen buffer are set aside at startup, before Wi-Fi and https split memory into small pieces.
- **AAC without SBR:** `patch_aac.py` builds ESP8266Audio's AAC decoder without SBR, the extra treble layer of AAC+ (HE-AAC). SBR alone needs about 50 KB of RAM in one piece, which won't fit next to Wi-Fi and https. AAC+ stations still play; they only lose the very top treble, which the built-in speaker can't reproduce anyway.
- **Screenshots:** press `p` on any screen (except while typing a Wi-Fi password) and the screen goes out over the USB log as hex. Save the log with `tools/listen-save.py` and turn it into PNGs with `tools/shot2png.py`; the pictures above were made that way.
- **Logs:** after Launcher starts the app, its own USB serial output stays silent, so logs go through the ESP32 ROM console, which still reaches USB at 115200 baud.

## Credits

Archy Radio is built on these open-source projects (the app image contains them, under their own licenses):

| Project | Used for | License |
| --- | --- | --- |
| [ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio) by Earle F. Philhower III | streaming and decoding | GPL-3.0 |
| ├ libmad (Underbit Technologies), inside ESP8266Audio | MP3 decoding | GPL-2.0 or later |
| └ Helix AAC decoder (RealNetworks), inside ESP8266Audio | AAC decoding | RPSL 1.0 |
| [M5Unified](https://github.com/m5stack/M5Unified), [M5Cardputer](https://github.com/m5stack/M5Cardputer), [M5GFX](https://github.com/m5stack/M5GFX) by M5Stack | display, keyboard, speaker; `AudioOutputM5Speaker` follows M5Unified's ESP8266Audio example | MIT |
| efont Unicode fonts, (c) 2000-2001 /efont/ The Electronic Font Open Laboratory, inside M5GFX | the on-screen text | BSD 3-clause |
| [ArduinoJson](https://arduinojson.org) by Benoît Blanchon | reading the station directory | MIT |
| [Arduino core for the ESP32](https://github.com/espressif/arduino-esp32) and ESP-IDF by Espressif | Wi-Fi, https, SD card, the web remote's server and archyradio.local | LGPL-2.1 / Apache-2.0 |

Station directory: [radio-browser.info](https://www.radio-browser.info), a free, community-run list. Stations and their streams belong to their broadcasters; Archy Radio only plays the public links they publish.

M5Stack and Cardputer are trademarks of M5Stack Technology Co., Ltd. Archy Radio is an independent project, not made or endorsed by M5Stack.

## License

Archy Radio's own source code is MIT; see [LICENSE](LICENSE).

The built app (`ArchyRadio.bin` and `ArchyRadio-merged.bin`) also contains the libraries listed under Credits, including ESP8266Audio (GPL-3.0), so the binary as a whole is distributed under GPL-3.0.

Made by [Othex Corp](https://othexcorp.com).
