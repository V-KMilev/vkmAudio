# Changelog

Notable changes to vkmAudio, newest first. Each release is tagged `vX.Y.Z`.

## 1.1.0

- **A clip that tells its length and holds no samples.** `Clip::makeUnheard` makes one, for a program that plays nothing but asks how long a sound is, such as a game's server. No device gives it a voice.

## 1.0.0

The first release: a game's sounds in 3D. The library mixes them, makes them quieter with distance and dull behind a wall, and lets them ring in the room that the player is in. It knows nothing of a game's entities, assets or physics. `vkm_audio` is a static library that uses your project's `glm` and `vkm_log`. It comes with miniaudio, which its own headers never include. The [README](README.md) has a first program, and [how it works](docs/how-it-works.md) explains the reasons.

- **The device.** A `Device` plays the mix through the system's audio device, or lets `render` pull it into a buffer (`openOffline`), as a test does.
- **No sound device is normal.** The mixer stays open without one and tries the default device again. A looping voice waits for it. A sound that plays once is refused after a device was lost or none was found, until one plays. When a device is lost, as when a headset is unplugged, `update` opens another, and what was being heard plays on. One long frame, or a stop at a breakpoint, does not count as a lost device. Opening happens in the background, so a frame never waits for an audio server.
- **Voices.** Each playing sound has a volume, a bus, a pitch, a place, a priority and the two distances between which it gets quieter. You can pause it, move it in time and change it while it plays. A stop or a pause fades it out in a few milliseconds, and silences at once one that no mix has reached. When as many play as you allow (`setVoiceLimit`, 128 until you set it), the priority and the loudness decide which sound gives way. A lower limit makes the weakest give way, down to it.
- **Buses.** A bus is a group of voices with one gain, such as a game's music. `VoiceParams::bus` puts a voice on one, and `setBusGain` sets its gain, under the master gain of `setMasterGain`. The voices that play follow both at once.
- **Loops.** A looping voice goes from its last sample to its first with no gap between them. Its position (`voiceCursor`) is always below the length of its clip. One that gives way at the voice limit waits, and plays on from where it stopped once it ranks high enough again, so a rain loop comes back after a burst of gunfire. A sound that plays once ends when it gives way.
- **Clips.** A `Clip` holds decoded samples, which its voices share. `decodeFile` reads wav, mp3 and flac files, and refuses one that would take more memory than you allow.
- **The world.** `Acoustics::blockedShare` measures how much of a sound the world stops, and `Acoustics::Ear` measures the room around the player and gives its reverb. Both use a ray cast that you supply. The reverb lasts as long as Eyring's formula gives for the room, and an opening takes all the sound that reaches it, so a room with an open door rings shorter than a closed one. The ear measures at the same pace at any frame rate, and traces the room only while a sound uses the reverb, so a program can have the walls alone.

What your code must do:

- **Call `update` once in each frame,** and `listen` in each frame that the ear moves. Call the device only from the main thread.
- **Give a sound with a place a mono clip.** The channels of a stereo clip keep their sides.
- **Keep the sum of the volumes low enough.** The mixer does not prevent clipping.
- **Fetch the submodule** miniaudio along with the library. It is written in C, so the build needs a C compiler too.
- **Build with GCC 15.2 or Clang 21.1.8,** C++17 and CMake 3.28, on Linux or Windows.
