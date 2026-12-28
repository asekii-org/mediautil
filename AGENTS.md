# mediautil for agents

Crystal shard: FFmpeg decoding of images, animations and video, PipeWire
sound. Linux only.

## Install and require

```yaml
dependencies:
  mediautil:
    github: asekii-org/mediautil
```

Needs `pkg-config`, a C compiler and the development packages of
`libavformat` (>= 61), `libavcodec`, `libavutil`, `libswscale`,
`libswresample`, `libpipewire-0.3`. `require "mediautil"`; everything is
under `MediaUtil`.

## API

- `MediaUtil.probe(path) : Info` (`duration : Time::Span`, `fps`, `width`,
  `height`, `sample_rate`, `channels`, `video?`, `audio?`).
- `MediaUtil::Image.read(path)`: all frames in memory, RGBA
  (`frames : Array(Frame)`, `Frame(pixels : Bytes, time, delay)`),
  `index_at(time, loop = true)`, `frame_at(time, loop = true)`,
  `animated?`, `duration`. A video gives its first frames.
- `MediaUtil::Player.new(path, audio = true, hardware = true)`; `play`,
  `pause`, `toggle`, `seek(time)`, `volume=`, `position`, `ended?`,
  `due?`, `close`. Poll `frame(pixels : Bytes) : Bytes | Dmabuf | Nil`
  (every few ms or each display frame); *pixels* is
  `info.width * info.height * 4` bytes.

## Gotchas

- The C part (`ext/media.c`) compiles at link time through `ext/build.sh`
  into `ext/media.o`; set `CC` to change the compiler. A missing
  `pkg-config` package fails the link. It compiles again when `media.c`
  changes or the libraries' versions differ from `ext/media.o.versions`.
- `frame` writes into *pixels* only on CPU decoding. With `hardware?` it
  returns `Dmabuf`s instead; their fds belong to the player and close
  after three more GPU frames or `close`. `hardware: false` always gives
  bytes.
- `frame` returns nil when no new frame is due, also while paused after a
  frame was handed out; `seek` makes the frame at the new time due, also
  when paused.
- Without a PipeWire server the player is silent and runs on the wall
  clock: `audio?` false, `warning` says why. `audio: false` leaves sound
  out on purpose.
- `ended?` is also true after `close`; `play` after the end starts over.
- Use a player from one thread at a time.
- `MediaUtil::Error` for unreadable or unsupported files; `ArgumentError`
  when *pixels* is too small.
- Guides in `guides/`: `images.rst` (probe, `Image`, `frame_at`) and
  `playback.rst` (`Player` loop, seeking, no-sound mode, `Dmabuf` fd
  lifetime). Every guide starts with a comment
  holding `title`, `description` and `tags` as YAML front matter.
