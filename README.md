# TinyDAW

**A compact music workstation for writing, performing and arranging songs.**

Build a beat, design a synth sound and arrange the parts on a timeline. Play pads with a keyboard, controller or MIDI device, then mix and export the result. TinyDAW is written in C for Windows and Linux.

**First session.** Open the House example, listen to a section, change the drum pattern and save a copy. [Your first minute](docs/manual.md#your-first-minute) walks you through getting started.

**Explore.** Try the Singer's Natural voice with a short phrase, or use Create → Random song for a new starting point. The optional Piper voice requires a separate installation.

[Latest release](https://github.com/WaywardSkylark/tinydaw/releases/latest) · [All releases](https://github.com/WaywardSkylark/tinydaw/releases)

![tinydaw playing the House example song](docs/screenshot.png)

## Get it

**Windows:** download the zip from the
[latest release](https://github.com/WaywardSkylark/tinydaw/releases/latest), unzip it and run
`tinydaw.exe`.

**Linux:**

```sh
# Arch / CachyOS
sudo pacman -S sdl2-compat sdl2_ttf libsndfile libsamplerate alsa-lib ttf-dejavu zenity espeak-ng
# Debian / Ubuntu
sudo apt install libsdl2-dev libsdl2-ttf-dev libsndfile1-dev libsamplerate0-dev libasound2-dev fonts-dejavu-core zenity espeak-ng

make && ./tinydaw
```

## Learn it

- [Your first minute](docs/manual.md#your-first-minute): from an example song to one of your own.
- [The manual](docs/manual.md): every panel, shortcut and option.
- [For developers](docs/developers.md): the code layout, the self-test and Windows builds.
- [tdaw-random](tools/README.md) is a separate random song generator in C, with a small window of its own; tinydaw's Create > Random song uses it.

## Development and attribution

Project direction by [WaywardSkylark](https://github.com/WaywardSkylark). AI coding agents implemented the software under my direction, coordinated through [PingPong](https://github.com/WaywardSkylark/pingpong). Models used include Claude Fable 5.2, Opus 5.5, and Deepseek v4.1 Flash.

## License

MIT — see [LICENSE](LICENSE). Third-party components and how they are linked: [THIRD_PARTY.md](THIRD_PARTY.md).
