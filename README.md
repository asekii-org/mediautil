# mediautil

Images, animations, video and sound for Crystal. FFmpeg decodes every
format it reads; PipeWire plays the sound. Frames come out as RGBA bytes,
or as Linux dma-bufs when the GPU decodes the video (VA-API), ready to
import into OpenGL or Vulkan without a copy.

Linux only.

## Installation

Add the dependency to your `shard.yml`:

```yaml
dependencies:
  mediautil:
    github: asekii-org/mediautil
```

System libraries: `libavformat` (61 or later), `libavcodec`, `libavutil`,
`libswscale`, `libswresample` and `libpipewire-0.3`, with their
development headers and `pkg-config`. A C compiler builds the shard's C
part the first time a program links (`CC` picks the compiler).

## Usage

```crystal
require "mediautil"

info = MediaUtil.probe("clip.webm")
info.width       # => 64
info.duration    # => 00:00:01
info.audio?      # => true

image = MediaUtil::Image.read("loading.gif")
image.frames.size                   # => 12
image.frame_at(250.milliseconds).pixels # RGBA, width * height * 4 bytes

player = MediaUtil::Player.new("clip.webm")
pixels = Bytes.new(player.info.width * player.info.height * 4)
player.play
until player.ended?
  case frame = player.frame(pixels)
  when Bytes             then show(frame)
  when MediaUtil::Dmabuf then import(frame)
  end
  sleep 4.milliseconds
end
player.close
```

### API

- `MediaUtil.probe(path) : Info` reads what a file holds without decoding:
  `duration`, `fps`, `width`, `height`, `sample_rate`, `channels`,
  `video?`, `audio?`.
- `MediaUtil::Image.read(path)` decodes every frame of a still,
  animation (GIF, APNG, WebP) or the start of a video into memory:
  `width`, `height`, `frames` (`Frame(pixels, time, delay)`), `duration`,
  `animated?`, `index_at(time, loop = true)`, `frame_at(time, loop = true)`.
  Frames shorter than 20 ms last 100 ms, as browsers show them.
- `MediaUtil::Player.new(path, audio = true, hardware = true)` decodes on
  threads of its own and times frames by the sound heard (the wall clock
  without sound): `play`, `pause`, `toggle`, `seek(time)`, `position`,
  `volume`/`volume=`, `playing?`, `ended?`, `due?`, `audio?`, `warning`,
  `hardware?`, `info`, `duration`, `close`, `open?`.
- `Player#frame(pixels)` returns *pixels* with the new frame written in,
  a `MediaUtil::Dmabuf` when the GPU decoded it, or nil when no new frame
  is due. *pixels* holds `width * height * 4` bytes.
- `MediaUtil::Dmabuf`: `fourcc`, `width`, `height`, `planes`
  (`Plane(fd, offset, stride)`), `modifier`, `matrix` (`BT601`, `BT709`,
  `BT2020`), `full_range?`. The descriptors stay open until the player
  hands out three more GPU frames or closes; import them before that.
- Failures raise `MediaUtil::Error` with FFmpeg's message.

## Guides

- [Probing and images](guides/images.rst): `MediaUtil.probe`, decoding
  pictures and animations with `Image`, picking frames by time
- [Playing video and sound](guides/playback.rst): the `Player` poll loop,
  seeking, volume, playing without sound, GPU frames as `Dmabuf`

## License

MIT
