# vkmAudio

A 3D mixer over miniaudio: a playback device, or a mix into a buffer; voices ranked by priority; linear or inverse distance rolloff; occlusion heard quieter and duller; one room's reverb; decoded clips whose samples the voices share; a decoder for wav, mp3 and flac; and the acoustics' estimates over a ray cast the caller supplies. It knows no engine - no entities, no assets, no physics - and keeps nothing but the voices it plays and the room the ear is in.

## Conventions

- Y is up and lengths are meters; the listener's up is passed in.
- Every gain is linear: 0.5 is half the amplitude. A negative or non-finite one is silence.
- A positioned voice wants a mono clip: each channel goes to the output channel it was written for, so a stereo clip only leans.
- `Device` is the main thread's alone, `render` included. Its other threads are miniaudio's, the mixer's among them, one while a device opens, and one as `close` ends it, so no call but `close` waits on an audio server, and `close` for `CLOSE_LIMIT` at most where a thread can start to end the device.
- No device is a normal state: the mixer stays open with none, a loop waits for one, a one-shot is refused once none is found and from a loss until one plays, and `update` tries the default device again, `REOPEN_INTERVAL` apart at the most often.

## A mix

```cpp
Vkm::Audio::Device device;
device.open();                                        // or openOffline(48000, 2), pumped by render()
Vkm::Audio::Clip clip;
Vkm::Audio::decodeFile("door.wav", clip, 64u << 20);  // refused past 64 MiB of samples
Vkm::Audio::VoiceParams params;
params.position = {2.0f, 0.0f, -3.0f};
const Vkm::Audio::VoiceId voice = device.play(clip, params);
device.listen(Vkm::Audio::Listener{ear, forward, up}, 1.0f);  // each frame
```

`docs/how-it-works.md` says what the device does with them, and why.

## Requirements

C++17, GCC 15.2 or Clang 21.1.8, CMake 3.28: the versions CI builds with, from `ci/toolchain.json`; through `g++` or `clang++` (clang-cl is refused), on Linux or on Windows.

## Use

Add it as a submodule, with its own submodule (miniaudio), and `add_subdirectory` it after the two targets it requires and does not vendor: `glm`, which crosses its API, and `vkm_log`. The build stops with the reason when either is missing. It builds `miniaudio` from `modules/miniaudio` itself.

```
git submodule add https://github.com/V-KMilev/vkmAudio.git modules/vkmAudio
git submodule update --init --recursive modules/vkmAudio
```

The library is `vkm_audio`, static and position-independent, for linking into a library of the consumer's own. Headers are included by the library's folder: `#include "vkm_audio/device.h"`; everything is in `Vkm::Audio`. miniaudio stays behind it: no header of the library includes miniaudio's.

| Option                  | Default | What                                                                        |
|-------------------------|---------|-----------------------------------------------------------------------------|
| `VKM_AUDIO_BUILD_TESTS` | `OFF`   | Builds `vkm_audio_tests`: each test a CTest of its own, labeled `vkm_audio` |

Its asserts follow vkmLog's one switch, `VKM_LOG_ASSERTS`, and otherwise the build type. Where they do not run, a call one would stop is refused, and logs why at Error in the assert's words.

## What it holds

| Header        | What                                                                                    |
|---------------|-----------------------------------------------------------------------------------------|
| `device.h`    | `Device`, `Listener`, `VoiceParams`, `VoiceId`, `Rolloff`, the voice limits             |
| `clip.h`      | `Clip`, valid by construction (`Clip::make`)                                            |
| `decode.h`    | `decodeFile`, what it answers (`Decoded`), `DECODABLE_EXTENSIONS`                       |
| `acoustics.h` | `Acoustics::`: occlusion and the room the ear is in (`Ear`), over any ray cast (`Cast`) |

Each is under `vkm_audio/`; the library's own headers are under `vkm_audio/detail/`, which no consumer includes.

## Tests

`tests/` holds the library's own suite, built with `VKM_AUDIO_BUILD_TESTS` on [vkmTest](https://github.com/V-KMilev/vkmTest), whose target `vkm_test` the consumer adds first: each test is `TEST("what works")` in `tests/<topic>.cpp`, a CTest named `vkm_audio: <what works>` and run in a process of its own, so `ctest -L vkm_audio` runs them in the tree of a consumer that calls `enable_testing()`, with `-C <config>` under a multi-config generator. They link the library alone and need no sound device: every mix is rendered offline into a buffer, every file decoded is written by the test, and the tests that need a device run a PulseAudio server of their own, skipped where none runs, or failed where `VKM_AUDIO_DEVICE_REQUIRED=1`, as CI sets it on Linux. Beside them, CTests of the library as a consumer builds it: its includes and its CMake.

## License

vkmAudio is source-available under the [vkmEngine License](LICENSE), the engine's own, which holds for each vkm library used alone. [CONTRIBUTING.md](CONTRIBUTING.md) says how a change is shared.
