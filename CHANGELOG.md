# Changelog

Notable changes to vkmAudio, newest first. Each release is tagged `vX.Y.Z`.

## 1.0.0

The first release: a 3D mixer over miniaudio, which comes with it. It knows no engine - no entities, no assets, no physics - and keeps nothing but the voices it plays and the room the ear is in. `vkm_audio` is a static library on the consumer's `glm` and `vkm_log`.

- **`Device`**: a playback device, or a mix into a buffer the caller pumps (`openOffline`, `render`). Voices are ranked by priority, fall off by linear or inverse distance, are heard quieter and duller where occluded and ring in one room's reverb, each to its last sample. No device is a normal state: the mixer stays open, a loop waits for one, and `update` tries the default device again.
- **`Clip`**: decoded samples the voices share, valid by construction (`Clip::make`).
- **`decodeFile`**: wav, mp3 and flac into a clip, refused past the samples the caller allows, saying every failure.
- **Acoustics** (`Acoustics::`): occlusion and the room the ear is in, estimated over a ray cast the caller supplies.

