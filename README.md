# vkmAudio

vkmAudio plays a game's sounds in 3D. It mixes them, makes them quieter with distance, makes them dull behind a wall, and lets them ring in the room the player is in. It plays through the system's audio device, or renders into a buffer, the same way on Windows and Linux.

It has three parts, which are headers under `vkm_audio/`:

| Part                              | What it gives a program                                                                                 |
|-----------------------------------|---------------------------------------------------------------------------------------------------------|
| [`device.h`](#the-device)         | The mixer and its playback device: voices, the ear, the master gain, the buses and the room's reverb    |
| [`clip.h` and `decode.h`](#clips) | A decoded sound, and a decoder for wav, mp3 and flac                                                    |
| [`acoustics.h`](#the-acoustics)   | How much of a sound the world blocks, and what reverb a room has, measured with rays                    |

A clip is a sound, and a voice is one playing of it. Each frame the game tells the device where the ear and the voices are:

```
a file --> decodeFile --> Clip --> Device::play --> a voice --> the mix --> the system's audio device
                                                      ^                 --> or render(), into a buffer
                       where it is, and how much of it is blocked
```

The library uses miniaudio inside, and no header of the library includes miniaudio's.

## A first program

```cpp
using namespace Vkm::Audio;

Device device;
device.open();  // or openOffline(48000, 2), and then render() gives the mix

Clip clip;
decodeFile("door.wav", clip, 64u << 20);  // refuses a file with more than 64 MiB of samples

VoiceParams params;
params.position = {2.0f, 0.0f, -3.0f};
const VoiceId voice = device.play(clip, params);

// Each frame:
device.listen(Listener{ear, forward, up});  // where the ear is
device.update();                            // frees the voices that ended, and looks after the device
```

`updateVoice(voice, params)` moves the voice while it plays, and `stopVoice(voice)` ends it.

## The parts

The headers document every call, and [how it works](docs/how-it-works.md) explains what happens behind them.

### The device

A `Device` is the mixer. `open` plays it through the default audio device, and `openOffline` lets `render` pull it into a buffer, as a test or a tool does. Only the main thread may call it.

**A voice is described by its `VoiceParams`:** volume, bus, pitch, looping, its place, the two distances between which it gets quieter, its priority, how much of it is blocked, and whether it rings in the room. A voice shares its clip's samples, so the clip may be freed while it plays.

- **Gains are linear.** A volume of 0.5 is half the amplitude.
- **Y is up, and lengths are in meters.** The listener brings its own up direction.
- **A voice with a place needs a mono clip.** A clip's channels keep their sides, so a stereo clip only leans to one side.
- **A bus is a group of voices with one gain,** such as a game's music. `setBusGain` sets it, and `setMasterGain` the gain over them all. The voices that play follow both at once.
- **`setVoiceLimit` says how many voices may play at once.** When there are that many, the priority and the loudness decide which sound gives way. One that plays once ends, and a loop waits until it would be heard again.

**Having no device is normal.** The mixer stays open without one, and `update` tries the default device again from time to time. A looping voice waits until a device plays. A voice that plays once is refused after a device was lost, or once the library knows that there is none. `isPlaying` says whether anything can be heard.

**On Windows, the sound stays on the device it opened** for as long as that one works. Another default device, such as a headset plugged in beside speakers, takes over when the old one stops, or when the program starts next.

**No call waits for the audio server, except `close`,** which gives up after `CLOSE_LIMIT`.

More: [the device](docs/how-it-works.md#the-device).

### Clips

A `Clip` holds a sound's decoded samples with their rate and channel count. It is either valid or empty: only `Clip::make` and `Clip::makeUnheard` fill one, and they refuse what no sound may have.

A program that plays nothing, such as a game's server, need not hold the samples. `Clip::makeUnheard` makes a clip that tells a sound's length (`duration`) and holds none, and `Device::play` gives it no voice.

`decodeFile` reads a wav, mp3 or flac file into a clip. It takes the most bytes the samples may need, because a small broken file can decode to gigabytes.

### The acoustics

`Acoustics` finds out what the world does to a sound, by casting rays. The caller gives it the ray cast: a callable that finds the nearest surface along a ray.

- **`blockedShare`** says how much of a sound is blocked on its way to the ear. It goes into `VoiceParams::occlusion`, and makes the voice quieter and duller.
- **`Ear`** measures the room that the ear is in, a few rays at a time, and gives the reverb for `Device::setRoomReverb`. It also decides which voices need new rays in a frame, and eases every change.

More: [the acoustics](docs/how-it-works.md#the-acoustics).

## Rules that hold everywhere

- **A call that a header rules out is the caller's error.** It is asserted, with the reason. Where asserts are off, the call is refused instead, and logs the same reason at Error. Nothing notices a call off the main thread.
- **A float that is not finite never breaks the mix.** Each header says what it counts as.

## Adding it to a project

Add the repository as a submodule, together with its own submodule, miniaudio:

```
git submodule add https://github.com/V-KMilev/vkmAudio.git modules/vkmAudio
git submodule update --init --recursive modules/vkmAudio
```

Then `add_subdirectory` it, after the two targets it needs and does not bring: `glm`, whose types are in its API, and `vkm_log` of [vkmLog](https://github.com/V-KMilev/vkmLog), which it logs through. The build stops and says so when one of them is missing. Link `vkm_audio`, a static library that can also be linked into a shared library of your own. Include headers by the library's folder, and find everything in `Vkm::Audio`:

```cpp
#include "vkm_audio/device.h"
```

**Requirements:** C++17 and CMake 3.28, with GCC 15.2 or Clang 21.1.8, the versions that CI builds with (`ci/toolchain.json`), on Linux or Windows. The compiler must run as `g++` or `clang++`; clang-cl is refused. miniaudio is C, so the library enables C as well as C++.

| Option                  | Default | What                                                                        |
|-------------------------|---------|-----------------------------------------------------------------------------|
| `VKM_AUDIO_BUILD_TESTS` | `OFF`   | Builds `vkm_audio_tests`: each test a CTest of its own, labeled `vkm_audio` |

Asserts follow vkmLog's switch, `VKM_LOG_ASSERTS`, or the build type when that is not set.

## Headers

Each header is under `vkm_audio/`. The library's own headers are under `vkm_audio/detail/`, and no program includes them.

| Header        | What                                                                                                                     |
|---------------|--------------------------------------------------------------------------------------------------------------------------|
| `device.h`    | `Device`, `Listener`, `VoiceParams`, `VoiceId`, `BusId`, `Rolloff`, and the limits on voices and on waiting for a device |
| `clip.h`      | `Clip`                                                                                                                   |
| `decode.h`    | `decodeFile`, its result `Decoded`, and `DECODABLE_EXTENSIONS`                                                           |
| `acoustics.h` | `Acoustics::Ear`, `blockedShare`, `castOcclusionRays`, and the caller's ray cast, `Cast`                                 |

## Tests

`VKM_AUDIO_BUILD_TESTS` builds the library's suite, in `tests/`. It uses [vkmTest](https://github.com/V-KMilev/vkmTest), so add its target `vkm_test` before the library. Each test is a `TEST("what works")` in `tests/<topic>.cpp`. It becomes a CTest named `vkm_audio: <what works>` and runs in a process of its own. In a project that calls `enable_testing()`, run them with `ctest -L vkm_audio`, and add `-C <config>` under a multi-config generator. Beside them, CTests check the library as a consumer builds it: its includes and its CMake.

The tests need no sound device. They render every mix into a buffer, and write every file that they decode. The tests of a playback device run a PulseAudio server of their own. Where none can run they are skipped, or they fail when `VKM_AUDIO_DEVICE_REQUIRED=1` is set, as CI does on Linux.

## License

vkmAudio is source-available under the [vkmEngine License](LICENSE), the engine's own, which holds for each vkm library used alone. [CONTRIBUTING.md](CONTRIBUTING.md) says how a change is shared.
