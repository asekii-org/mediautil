module MediaUtil
  # Plays a video or audio file: decodes on threads of its own, plays the
  # sound through PipeWire and hands out each frame when its time comes,
  # timed by the sound actually heard.
  #
  # ```
  # player = MediaUtil::Player.new("clip.webm")
  # pixels = Bytes.new(player.info.width * player.info.height * 4)
  # player.play
  # loop do
  #   case frame = player.frame(pixels)
  #   when Bytes             then show(frame) # RGBA, written into pixels
  #   when MediaUtil::Dmabuf then import(frame)
  #   end
  #   break if player.ended?
  #   sleep 4.milliseconds
  # end
  # player.close # frees the decoders and the sound stream
  # ```
  #
  # Without a PipeWire server the player plays silently, timed by the wall
  # clock; `#warning` says why. A player is used from one thread at a time.
  class Player
    getter info : Info
    # Returns the volume, 1.0 by default.
    getter volume : Float64 = 1.0
    getter? playing = false
    # Returns true when the GPU decodes the video: `#frame` hands out
    # `Dmabuf`s instead of writing pixels.
    getter? hardware : Bool

    @player : LibMedia::Player

    # Opens the file at *path*; *audio* false leaves the sound out;
    # *hardware* decodes the video on the GPU through VA-API when the
    # driver supports its codec, else on the CPU.
    #
    # Raises `Error` when it is no media file or holds neither video nor
    # audio.
    def initialize(path : String | Path, audio : Bool = true, hardware : Bool = true)
      err = Bytes.new(LibMedia::ERRLEN)
      @player = LibMedia.am_player_open(path.to_s, audio ? 1 : 0, hardware ? 1 : 0, err)
      raise Error.new(MediaUtil.message(err)) if @player.null?
      LibMedia.am_player_info(@player, out info)
      @info = Info.new(info)
      @hardware = LibMedia.am_player_hardware(@player) != 0
    end

    # Returns the length of the file.
    def duration : Time::Span
      @info.duration
    end

    # Returns true while the sound plays; false without audio, with
    # `audio: false` or when PipeWire failed (see `#warning`).
    def audio? : Bool
      open? && LibMedia.am_player_audio_ok(@player) != 0
    end

    # Returns why the sound does not play, or nil.
    def warning : String?
      return unless open?
      text = String.new(LibMedia.am_player_warning(@player))
      text.empty? ? nil : text
    end

    # Returns the time played.
    def position : Time::Span
      return Time::Span.zero unless open?
      LibMedia.am_player_clock(@player).seconds
    end

    # Starts or resumes playing, from the start when it had ended.
    def play : Nil
      return unless open?
      seek(Time::Span.zero) if ended?
      LibMedia.am_player_play(@player, 1)
      @playing = true
    end

    # Stops playing at the current position.
    def pause : Nil
      return unless open? && @playing
      LibMedia.am_player_play(@player, 0)
      @playing = false
    end

    # Plays when paused, pauses when playing.
    def toggle : Nil
      @playing ? pause : play
    end

    # Jumps to *time*; `#frame` then hands out the frame there, also when
    # paused.
    def seek(time : Time::Span) : Nil
      return unless open?
      LibMedia.am_player_seek(@player, Math.max(time.total_seconds, 0.0))
    end

    def volume=(volume : Number) : Float64
      @volume = Math.max(volume.to_f, 0.0)
      LibMedia.am_player_volume(@player, @volume.to_f32) if open?
      @volume
    end

    # Returns true once everything was played; also after `#close`.
    def ended? : Bool
      !open? || LibMedia.am_player_ended(@player) != 0
    end

    # Returns true when a frame not handed out yet is due now.
    def due? : Bool
      open? && LibMedia.am_player_due(@player, LibMedia.am_player_clock(@player)) != 0
    end

    # Hands out the frame due now when it was not handed out yet: returns
    # *pixels* after writing the frame into it as RGBA, a `Dmabuf` when the
    # GPU decoded it, or nil without a new frame (or video).
    #
    # *pixels* must hold `info.width * info.height * 4` bytes; raises
    # `ArgumentError` when it is smaller.
    def frame(pixels : Bytes) : Bytes | Dmabuf | Nil
      return unless open? && @info.video?
      size = @info.width * @info.height * 4
      raise ArgumentError.new("frame: #{pixels.size} bytes, need #{size}") if pixels.size < size
      t = LibMedia.am_player_clock(@player)
      return if LibMedia.am_player_due(@player, t) == 0
      case LibMedia.am_player_frame(@player, t, pixels.to_unsafe, out buf, out _)
      when 1 then pixels
      when 2 then Dmabuf.new(buf)
      end
    end

    # Stops playing and frees the decoders and the sound stream. Further
    # calls do nothing.
    def close : Nil
      return unless open?
      @playing = false
      LibMedia.am_player_close(@player)
      @player = Pointer(Void).null
    end

    def open? : Bool
      !@player.null?
    end

    # :nodoc:
    def finalize
      LibMedia.am_player_close(@player) unless @player.null?
    end
  end
end
