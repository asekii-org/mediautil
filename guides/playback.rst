..
   ---
   title: Playing video and sound
   description: Play video and sound, and show each frame when it is due.
   tags: [video, audio, playback, pipewire]
   ---

Playing video and sound
=======================

``MediaUtil::Player`` decodes a file on its own threads, plays its sound
through PipeWire and hands out video frames when they are due. The sound
sets the clock: a frame is due when the sound heard has reached its time.

Opening and polling
-------------------

.. code-block:: crystal

   require "mediautil"

   player = MediaUtil::Player.new("clip.webm", hardware: false)
   pixels = Bytes.new(player.info.width * player.info.height * 4)
   player.play
   until player.ended?
     if player.frame(pixels)
       show(pixels)
     end
     sleep 4.milliseconds
   end
   player.close

``frame(pixels)`` returns nil when no new frame is due, so call it as
often as the view redraws, and draw only when it returns something.
*pixels* receives RGBA bytes, ``width * height * 4`` of them; a smaller
buffer raises ``ArgumentError``. Allocate it once and reuse it.

``due?`` tells whether a frame is waiting without taking it, so a window
can sleep until the next one.

Controlling playback
--------------------

- ``play``, ``pause`` and ``toggle`` start and stop; ``playing?`` reads
  the state.
- ``seek(time)`` jumps; the frame at the new time is due next, even while
  paused, so a paused view shows where it landed.
- ``position`` is the time heard, ``duration`` the file's length.
- ``volume=`` takes a number (1.0 is the file's level) and returns the
  value set.
- ``ended?`` turns true at the end and after ``close``. ``play`` after
  the end starts over.

While paused, ``frame`` returns nil once the current frame was handed
out.

Without sound
-------------

Pass ``audio: false`` to play the picture only. When PipeWire is not
running the player plays silently too: it runs on the wall clock,
``audio?`` is false and ``warning`` says why. Show the warning rather
than failing.

.. code-block:: crystal

   player = MediaUtil::Player.new("clip.webm")
   if msg = player.warning
     STDERR.puts "no sound: #{msg}"
   end

Threads and closing
-------------------

Use a player from one thread at a time. ``close`` stops the decoding
threads and the sound; ``open?`` is false after it. Close every player:
its threads and buffers live until then.

GPU frames
----------

With ``hardware: true`` (the default) the player decodes on the GPU when
the driver can, and ``frame`` may return a ``MediaUtil::Dmabuf`` instead
of ``Bytes``. ``hardware?`` tells whether it does; with
``hardware: false`` frames are always bytes.

.. code-block:: crystal

   case f = player.frame(pixels)
   when Bytes
     upload(pixels)
   when MediaUtil::Dmabuf
     import(f)
   end

A ``Dmabuf`` describes the frame in GPU memory:

- ``fourcc``, the DRM format (often NV12), ``width``, ``height``;
- ``planes``, each a ``Plane`` with ``fd``, ``offset`` and ``stride``;
- ``modifier``, the DRM format modifier;
- ``matrix`` (``BT601``, ``BT709``, ``BT2020``) and ``full_range?``, the
  colour conversion to apply when sampling YUV.

Import it with EGL (``EGL_LINUX_DMA_BUF_EXT``, passing each plane's fd,
offset, stride and the modifier) and sample it as an external texture.
The gfxutil shard imports dma-bufs this way.

The file descriptors belong to the player. They stay open until it has
handed out three more GPU frames, or closes. Import a frame before then
and never close its fds yourself.
