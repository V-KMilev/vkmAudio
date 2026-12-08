# How vkmAudio works

What the device does with its voices, and how the acoustics measure a space. The [README](../README.md) says what the library is, and the headers document every call; this page explains what happens behind them and why.

## The device

`Device` is the library's way to miniaudio's mixer, and `decodeFile` its way to miniaudio's decoders.

**The path of a voice.** A voice reads its clip's samples in place. They go through a reader of the library's own, which turns them into floats, and then through miniaudio, which changes their pitch and places them. The voice's filter follows, which holds its volume and the low-pass of its occlusion (`VoiceFilter`, in `vkm_audio/detail/voice_filter.h`). The room's reverb node comes next, if the voice asks for it (`ReverbTank`, in `vkm_audio/detail/reverb_tank.h`), and last a filter that holds the master gain. What the main thread sets of a filter or of the reverb reaches the mixer's thread as atomics.

**A volume or an occlusion that changes does not click.** The filter moves to the new value in a straight line, across the next block that it mixes. The bus gains and the master gain move the same way, so a loud mix can be muted in one call.

**Why the library has its own reader.** When a source gives miniaudio (0.11.25) another format than float, miniaudio converts it block by block, and drops the block in which the source ends. A clip would lose its end, and a clip shorter than a block would not be heard at all. The reader gives floats, converted as miniaudio would, which avoids that. After the clip's end it also gives a few frames of silence, as many as the sound's resampler holds back, so that the clip's last frame comes out.

**A looping voice has no seam.** Its clip's first frame follows the last one, and no silence comes between them. The reader starts the clip again itself, because miniaudio would do it as it reads, up to 512 frames ahead of what is heard. The voice then goes on or ends as its `loop` says when the last frame is played.

### The known races are miniaudio's

ThreadSanitizer reports races inside miniaudio. It writes some values without a guard while the mixer reads them, in `listen`: the listener's up direction and its enabled flag. One block of the mix may then read a value that is only half written.

These races stay, because only a fork of miniaudio could fix them. Nothing of the library's own races.

### The voice limit

When as many voices play as `setVoiceLimit` allows, a new sound takes the place of one that ranks below it. `Device::play` says how voices rank. A voice is ranked by the gain it is heard at, with its bus's gain, so a bus that is turned down gives way first. A lower limit makes the weakest give way at once, down to it. So music with a higher priority is never cut, and a gunshot takes the place of a distant footstep.

**A loop that gives way waits.** It leaves the mix but keeps its place in its clip, and `isVoiceActive` stays true. A loop that finds no voice to give way at its start waits too. Each `update` gives the strongest waiting loop a place when one is free, or when it ranks above the weakest voice that plays, which then gives way in turn. The waiting loop plays on from where it stopped. So a rain loop that a burst of gunfire pushed out comes back once the shots end, and the game never has to start it again. A sound that plays once ends when it gives way, and is refused when nothing gives way to it, because it would be heard after its moment.

A warning is logged once each time the limit is reached. The limit does not prevent clipping: keeping the sum of the gains low enough is up to the caller.

### Distance

A voice with a place gets quieter from full volume at `minDistance` to silence at `maxDistance`, along its `rolloff`. `Linear` is miniaudio's own curve. `Inverse` is the library's, because miniaudio's inverse curve never reaches silence. The library applies it as a gain on top of a flat curve, and works it out again as the ear moves.

### No device is a normal state

The README says what a program hears and sees without a device. To reach that state on a machine that has sound:

```bash
PULSE_SERVER=/nonexistent ALSA_CONFIG_PATH=/nonexistent <program>
```

**The device has a thread of its own.** Opening a device takes milliseconds, but it waits for as long as its audio server does not answer. So the caller's thread never does it. `open` makes the mixer, and starts the device's thread, which opens the device. `update`, each frame, looks whether that thread is done. For each later attempt, `update` asks the same thread again, at least `REOPEN_INTERVAL` apart.

**Everything of a device happens on that thread,** from making its backend to releasing it. On Windows, miniaudio enters COM on the thread that makes a backend, and leaves it on the thread that releases it. Were these two threads, one would leave COM without having entered it, and the other would never leave it.

**When a device counts as playing.** It plays once it pulls the mix after its start has returned. The start itself may already fill the stream, as PulseAudio's does.

**When there is none.** The library logs this once, when no device was found, or when one has not answered or not played within `UNPULLED_LIMIT`. A one-shot that was asked for while the first device opened waited for it, and is now let go. From then on every one-shot is refused until a device plays, because its moment would pass before it was heard. A loop always waits. Nothing is mixed in the meantime, so a voice that is stopped then goes at once, because its fade runs on the mix's clock, which stands still.

**When a device is lost.** It is lost when it stops by itself, for example because a headset was unplugged. It is also lost when it has not pulled the mix for `UNPULLED_LIMIT`, because PulseAudio leaves the device started when its server goes away, or when its sink does and there is no other. That time is counted in the caller's frames, and each frame counts for at most as long as the one before it. A process that was stopped at a breakpoint, whose device stopped too, or one frame that took long, is then no loss.

`update` notices the loss. It first lets go of the one-shots that no mix has reached, because a new device would play them late and all at once. Then it opens another device. What was already being heard plays on.

**When a device opens but never plays,** as on a suspended sink, the log says so once, as for an attempt that fails. The next attempt starts when the device has pulled nothing for `UNPULLED_LIMIT`.

**Closing.** `close` asks the device's thread to end the device, and waits for it. An attempt that is running ends first. An audio server that has stopped answering would hold that thread forever, so after `CLOSE_LIMIT` `close` lets go of it. The thread then keeps the device, the backend, the mixer's graph and miniaudio's log, but no voices, and releases them when it ends. They use nothing of the caller's, and their lines no longer reach the caller's log.

**What is tested.** The suite loses a device under a PulseAudio server of its own, where one can run (`tests/device.cpp`). Which thread makes and releases a backend is tested on a stand-in for miniaudio's device, on Linux and on Windows (`tests/device_thread.cpp`). No test loses a WASAPI or an ALSA device. Only unplugging the output during a game checks those.

**On Windows, the sound does not follow a new default device** while the old one still works. When headphones are plugged in beside speakers that stay a device of their own, the sound stays on the speakers. miniaudio could follow the default device, but that is turned off, because it restarts the device from a thread of miniaudio's and would race the device's.

## The acoustics

`Acoustics` estimates what the world does to a sound. It casts rays, and every ray is the caller's cast (`Cast`): a `bool(origin, direction, reach, Strike&)` that finds the nearest surface.

### Occlusion

`castOcclusionRays` casts rays from the ear to the sound's middle and to four points around it, so a doorway lets part of the sound through. The share of them that is stopped is the occlusion (`blockedShare`).

The occlusion lowers the voice's gain (`occludedGain`) and the cutoff of its low-pass, which falls on a logarithmic scale (`occludedCutoff`). `Ear::easeOcclusion` moves it frame by frame, so one hears a door open.

Each voice is measured twice in the time that its occlusion takes to follow. `Ear::asksOcclusion` says when a voice has its turn. The turns are spread over the frames, so many voices share their cost evenly between them.

### The room

Rays leave the ear in `ROOM_WINDOW` directions, which cover the sphere evenly. Each ray bounces `ROOM_BOUNCES` times.

- **How closed in the space is** is the share of the rays' legs that struck something.
- **How big it is** is the mean length of the legs that struck, which is the mean free path.
- **The decay** is Eyring's reverberation time for that mean free path (`vkm_audio/detail/room.h`). An opening counts as a wall that takes all the sound. Open ground has no reverb.

`Ear` keeps the last rays, so the estimate follows the ear from room to room. How many it replaces in a frame follows from the time that has passed, so the pace is the same at any frame rate. It casts them only while a sound that uses the reverb plays.

The reverb that it gives moves slowly toward what the rays say, so one hears a hall open up when walking into it. All rays are replaced twice in the time that it takes, or it would follow the noise of one set.
