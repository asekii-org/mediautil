module MediaUtil
  # One picture of an `Image`: straight RGBA pixels, rows of `width * 4`
  # bytes, top first, shown at *time* for *delay*.
  record Frame, pixels : Bytes, time : Time::Span, delay : Time::Span

  # A decoded still or animated image: every frame in memory.
  #
  # Reads anything FFmpeg decodes as pictures: PNG, APNG, GIF, JPEG, WebP
  # stills, BMP, TIFF and more. For video, use a `Player`, which decodes as
  # it plays.
  #
  # ```
  # logo = MediaUtil::Image.read("logo.gif")
  # logo.animated?                      # => true
  # logo.frame_at(1.second).pixels.size # => logo.width * logo.height * 4
  # ```
  class Image
    # Delays below this are shown at `SHORT_DELAY`, as browsers do with GIFs.
    private MIN_DELAY   = 20.milliseconds
    private SHORT_DELAY = 100.milliseconds

    getter width : Int32
    getter height : Int32
    getter frames : Array(Frame)
    # Returns the time all frames take once.
    getter duration : Time::Span

    # Decodes the image at *path*.
    #
    # Raises `Error` when it is no image or decoding fails.
    def self.read(path : String | Path) : Image
      err = Bytes.new(LibMedia::ERRLEN)
      reader = LibMedia.am_reader_open(path.to_s, err)
      raise Error.new(MediaUtil.message(err)) if reader.null?
      begin
        LibMedia.am_reader_info(reader, out info)
        size = info.width * info.height * 4
        pixels = [] of Bytes
        times = [] of Float64
        lengths = [] of Float64
        loop do
          buffer = Bytes.new(size)
          case LibMedia.am_reader_next(reader, buffer, out pts, out length)
          when 1
            pixels << buffer
            times << pts
            lengths << length
          when 0 then break
          else        raise Error.new(String.new(LibMedia.am_reader_error(reader)))
          end
        end
        raise Error.new("#{path}: no frames in it") if pixels.empty?
        new(info.width, info.height, pixels, times, lengths)
      ensure
        LibMedia.am_reader_close(reader)
      end
    end

    private def initialize(@width, @height, pixels : Array(Bytes), times : Array(Float64), lengths : Array(Float64))
      at = Time::Span.zero
      @frames = pixels.map_with_index do |px, i|
        delay = if i + 1 < times.size && !times[i].nan? && !times[i + 1].nan?
                  times[i + 1] - times[i]
                else
                  lengths[i]
                end.seconds
        delay = SHORT_DELAY if pixels.size > 1 && delay < MIN_DELAY
        frame = Frame.new(px, at, delay)
        at += delay
        frame
      end
      @duration = at
    end

    # Returns true when the image has more than one frame.
    def animated? : Bool
      @frames.size > 1
    end

    # Returns the index of the frame shown *time* after the start; *loop*
    # repeats the frames, else the last one stays.
    def index_at(time : Time::Span, loop : Bool = true) : Int32
      return 0 unless animated? && @duration > Time::Span.zero
      time = loop ? Time::Span.new(nanoseconds: (time.total_nanoseconds % @duration.total_nanoseconds).to_i64) : time
      return @frames.size - 1 if time >= @duration
      (@frames.bsearch_index { |f| f.time + f.delay > time } || @frames.size - 1).to_i32
    end

    # Returns the frame shown *time* after the start: see `#index_at`.
    def frame_at(time : Time::Span, loop : Bool = true) : Frame
      @frames[index_at(time, loop)]
    end
  end
end
