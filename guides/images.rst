..
   ---
   title: Probing and images
   description: Read what a media file holds, and decode pictures and animations into memory.
   tags: [probe, images, animation, decoding]
   ---

Probing and images
==================

``require "mediautil"`` gives ``MediaUtil.probe``, which reads what a file
holds, and ``MediaUtil::Image``, which decodes a picture or an animation
into memory. Both raise ``MediaUtil::Error`` with FFmpeg's message when a
file cannot be read.

Probing a file
--------------

``MediaUtil.probe(path)`` returns an ``Info`` without decoding anything:

.. code-block:: crystal

   require "mediautil"

   info = MediaUtil.probe("clip.webm")
   info.duration    # => 00:00:01.003000000
   info.width       # => 64
   info.height      # => 32
   info.fps         # => 20.0
   info.video?      # => true
   info.audio?      # => true

``sample_rate`` and ``channels`` describe the sound; they are 0 when
``audio?`` is false. Use ``probe`` to size a view before playing, or to
choose between ``Image`` and ``Player``.

Decoding an image
-----------------

``Image.read(path)`` decodes every frame at once, as RGBA bytes, top row
first, ``width * 4`` bytes a row. It reads PNG and APNG, GIF, JPEG, WebP,
BMP and TIFF; a video gives its first frames.

.. code-block:: crystal

   img = MediaUtil::Image.read("anim.gif")
   img.width              # => 8
   img.height             # => 8
   img.frames.size        # => 3
   img.animated?          # => true
   img.duration           # => 00:00:00.600000000
   img.frames.first.pixels.size # => 256

Each ``Frame`` has ``pixels``, ``time`` (when it starts) and ``delay``
(how long it shows). Frames that ask for less than 20 ms show for 100 ms,
as browsers do, so a GIF written with a zero delay does not spin.

The whole animation stays in memory: a long GIF of large frames costs
``width * height * 4`` bytes per frame. Use a ``Player`` for anything that
is really a video.

Animating
---------

``frame_at(time)`` returns the frame showing *time* after the start, and
``index_at(time)`` its index. Both loop by default; with ``loop: false``
the last frame stays after the end.

.. code-block:: crystal

   img.index_at(img.duration + 1.millisecond)    # => 0
   img.index_at(img.duration * 2, loop: false)   # => 2

A view keeps the time it started and asks for the frame at each redraw:

.. code-block:: crystal

   start = Time.instant
   loop do
     frame = img.frame_at(Time.instant - start)
     draw(frame.pixels, img.width, img.height)
     sleep frame.delay
   end

A still image has one frame and ``animated?`` false; ``frame_at`` always
returns it.

Errors
------

.. code-block:: crystal

   begin
     MediaUtil::Image.read("missing.png")
   rescue e : MediaUtil::Error
     e.message # => "missing.png: No such file or directory"
   end
