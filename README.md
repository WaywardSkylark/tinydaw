# tinydaw

A music sequencer for Windows and Linux. Make drum patterns, synth sounds and chords, then arrange
them on a timeline. Play the pads live with a keyboard, controller or MIDI device, add vocals with
the Singer, mix the tracks and export the song.

![tinydaw playing the House example song](docs/screenshot.png)

## Get it

**Windows:** download the zip from the
[latest release](https://github.com/WaywardSkylark/tinydaw/releases/latest), unzip it and run
`tinydaw.exe`.

**Linux:**

```sh
# Arch / CachyOS
sudo pacman -S --needed base-devel sdl2-compat sdl2_ttf libsndfile libsamplerate alsa-lib ttf-dejavu zenity espeak-ng
# Debian / Ubuntu
sudo apt install build-essential pkg-config libsdl2-dev libsdl2-ttf-dev libsndfile1-dev libsamplerate0-dev libasound2-dev fonts-dejavu-core zenity espeak-ng

make && ./tinydaw
```

## Learn it

- [Your first minute](docs/manual.md#your-first-minute): from an example song to one of your own.
- [The manual](docs/manual.md): every panel, shortcut and option.
- [For developers](docs/developers.md): the code layout, the self-test and Windows builds.
- [tdaw-random](tools/README.md) is a separate random song generator in C, with a small window of its own. On Linux, build it with `make -C tools` and tinydaw's Create > Random song uses it. Not on Windows yet.

## Development and attribution

Development was coordinated through [pingpong](https://github.com/WaywardSkylark/pingpong).
Coding agents contributed to the implementation using Claude Fable 5.2, Opus 5.5, and DeepSeek v4.1 Flash.

## License

MIT — see [LICENSE](LICENSE). Third-party components and how they are linked: [THIRD_PARTY.md](THIRD_PARTY.md).
