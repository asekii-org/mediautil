module MediaUtil
  # Raised when a file cannot be opened or decoded.
  class Error < Exception
  end

  # What a media file holds, as `MediaUtil.probe` reads it.
  struct Info
    # Returns the length of the file, zero when unknown (a still image).
    getter duration : Time::Span
    # Returns the frame rate of the video, zero when unknown.
    getter fps : Float64
    # Returns the width frames are shown at, in pixels; zero without video.
    getter width : Int32
    # Returns the height of the frames in pixels; zero without video.
    getter height : Int32
    getter sample_rate : Int32
    getter channels : Int32
    getter? video : Bool
    getter? audio : Bool

    # :nodoc:
    def initialize(info : LibMedia::Info)
      @duration = info.duration.seconds
      @fps = info.fps
      @width = info.width
      @height = info.height
      @sample_rate = info.sample_rate
      @channels = info.channels
      @video = info.has_video != 0
      @audio = info.has_audio != 0
    end
  end

  # Returns what the file at *path* holds without decoding it.
  #
  # Raises `Error` when it is no media file or holds neither video nor
  # audio.
  def self.probe(path : String | Path) : Info
    err = Bytes.new(LibMedia::ERRLEN)
    raise Error.new(message(err)) if LibMedia.am_probe(path.to_s, out info, err) != 0
    Info.new(info)
  end
end
