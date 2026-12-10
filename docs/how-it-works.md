# How vkmAudio works

What the device does with the voices it is handed, and how the acoustics measure a space. The API is in the headers; this page is what they cannot say.

## The device

`Device` is the mixer's surface onto miniaudio, and `decodeFile` the decoder's. A voice reads its clip's samples in place, as floats through a reader of the library's own (miniaudio drops the last block it reads of a source it converts itself, and with it all of a clip shorter than a block; past the clip's end the reader gives the frames of silence the sound's resampler holds back, so its last frame comes out too), and runs through its own low-pass to the output, or through the room's reverb node (`ReverbTank`, `vkm_audio/detail/reverb_tank.h`) when it rings in the room; the reverb's decay and level cross to the mixer thread as atomics (`setRoomReverb`).

### The known races are miniaudio's

ThreadSanitizer reports races inside miniaudio on what it writes unguarded as the mixer reads it: a voice's volume, a low-pass's coefficients and shape as it is retuned, and the listener's world-up and its enabled flag (`listen`). One block of the mix may read one of them half-written as it changes. They are left alone: fixing them means forking miniaudio, and no state of the library's own races.

### The voice budget

`MAX_ACTIVE_VOICES` caps live voices. At it, a new sound takes the place of a voice it outranks or is refused (`Device::play` says which gives way); a voice a pause holds is kept. So music raised above the rest is never cut, and a gunshot takes a distant footstep's place. It logs once per saturation, and it does not prevent clipping: gain staging is the caller's.

### Distance

A positioned voice fades from full volume at `minDistance` to silence at `maxDistance` by its `rolloff`. `Linear` is miniaudio's own curve; `Inverse` is the library's, applied as a gain over a flat curve, since miniaudio's inverse model never reaches silence, and redone as the ear moves.

### No device is a normal state

The README's conventions say what a caller sees with no audio. To reach that path on a machine with sound:

```bash
PULSE_SERVER=/nonexistent ALSA_CONFIG_PATH=/nonexistent <program>
```

Opening a device blocks, for milliseconds or, where an audio server does not answer, for as long as it does not, so it is never the caller that opens one: `open` starts the mixer, at 48 kHz in stereo, which a device converts to its own, and opens the device on a thread of its own, and `update`, each frame, takes what that found; every later open goes the same way, the attempts `REOPEN_INTERVAL` apart at the most often. A device plays once it pulls the mix after its start returns, as a start may fill the stream first (PulseAudio's does). A one-shot asked for as the first device opens waits for it. Once none is found, or one has not answered or played in `UNPULLED_LIMIT`, that is said once, the one-shots that waited are let go, and until a device plays a one-shot is refused, as its moment would pass before it was heard. A loop always waits, and nothing is mixed meanwhile; a voice stopped then is let go at once, as its ramp runs on the mix's clock.

A device is lost when it stops by itself (a headset unplugged), or when it goes `UNPULLED_LIMIT` without pulling the mix: PulseAudio keeps the device started when its server goes away, or the stream's sink with no other to move it to. That time is counted in the caller's frames, each counting a tenth of a second at most, so a process stopped at a breakpoint, or a frame that hitched, is no loss. `update` sees the loss, lets go of the one-shots asked for before it that no mix has reached, which a new device would play late, all at once, and only then opens another; what was heard carries on, and until a device plays again a one-shot is refused. A device that opens and never plays, on a sink suspended, is said once, as an attempt that fails is, and tried again `UNPULLED_LIMIT` on.

`close` ends the device on a thread of its own too, and waits `CLOSE_LIMIT` for it: past it, the server has stopped answering, and `close` says so and lets go. That thread then holds the device, the backend and the mixer's graph, the voices gone, and ends them if the server answers, or with the program; nothing of the caller's reaches them, nor do their lines the log.

The suite loses a device under a PulseAudio server of its own where one runs (`tests/device.cpp`); no test loses a WASAPI or ALSA device: only unplugging the output mid-game checks those.

On Windows the output follows the default device only when the old one is lost: headphones plugged in beside speakers that stay a device of their own leave the sound on the speakers. miniaudio's own rerouting, which would follow them, is off, as it restarts the device from its thread and would race the opener.

## The acoustics

`Acoustics::` estimates what the world does to a sound from rays over a cast the caller supplies, a `bool(origin, direction, reach, Strike&)` answering the nearest surface. It knows no world of its own: every ray is the caller's cast.

**Occlusion.** `castOcclusionRays` casts from the ear to a sound's middle and to four points around it, so a doorway lets part of a sound through. The share stopped (`blockedShare`) is the occlusion: its gain (`occludedGain`) and a low-pass falling on a logarithmic scale (`occludedCutoff`); `Ear::easeOcclusion` eases it frame by frame, so a door opening is heard opening. A voice's rays are paced with the room's: `Ear::asksOcclusion` asks each voice again only as the ear listens, and from `Ear::OCCLUSION_VOICES_PER_LISTEN` voices on each in its turn, so many voices cost no more rays a listen. The rays ask the world through the caller's cast, borrowed for the call (`Cast`), which passes through the body a sound sits in.

**The room.** Rays leave the ear along an even lattice of `ROOM_WINDOW` directions, a few at a time, and bounce `ROOM_BOUNCES` times. The share of their legs that struck is how shut in the space is, and the struck legs' mean length how big; Eyring's reverberation time over that mean free path sets the decay (`vkm_audio/detail/room.h`). Open ground has none. `Ear` keeps the rays as a rolling window, renewed a few at each listen, so the estimate follows the ear from room to room; it listens only while a sound the room shapes plays, and the reverb it hands back eases toward what the window says, so walking into a hall is heard opening up.
