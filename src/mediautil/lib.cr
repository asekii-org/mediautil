module MediaUtil
  # :nodoc:
  # Binds ext/media.c, compiled when the program links.
  @[::Link(ldflags: "`sh #{__DIR__}/../../ext/build.sh`")]
  lib LibMedia
    ERRLEN = 256

    struct Info
      duration : Float64
      fps : Float64
      width : Int32
      height : Int32
      has_video : Int32
      has_audio : Int32
      sample_rate : Int32
      channels : Int32
    end

    struct Dmabuf
      fourcc : UInt32
      width : Int32
      height : Int32
      planes : Int32
      fd : StaticArray(Int32, 4)
      offset : StaticArray(UInt32, 4)
      pitch : StaticArray(UInt32, 4)
      modifier : UInt64
      matrix : Int32
      full_range : Int32
    end

    alias Reader = Void*
    alias Player = Void*

    fun am_probe(path : UInt8*, info : Info*, err : UInt8*) : Int32

    fun am_reader_open(path : UInt8*, err : UInt8*) : Reader
    fun am_reader_info(r : Reader, info : Info*) : Void
    fun am_reader_next(r : Reader, dst : UInt8*, pts : Float64*, duration : Float64*) : Int32
    fun am_reader_error(r : Reader) : UInt8*
    fun am_reader_close(r : Reader) : Void

    fun am_player_open(path : UInt8*, audio : Int32, hw : Int32, err : UInt8*) : Player
    fun am_player_hardware(p : Player) : Int32
    fun am_player_info(p : Player, info : Info*) : Void
    fun am_player_audio_ok(p : Player) : Int32
    fun am_player_warning(p : Player) : UInt8*
    fun am_player_clock(p : Player) : Float64
    fun am_player_play(p : Player, play : Int32) : Void
    fun am_player_seek(p : Player, t : Float64) : Void
    fun am_player_volume(p : Player, volume : Float32) : Void
    fun am_player_due(p : Player, t : Float64) : Int32
    fun am_player_frame(p : Player, t : Float64, dst : UInt8*, buf : Dmabuf*, pts : Float64*) : Int32
    fun am_player_ended(p : Player) : Int32
    fun am_player_close(p : Player) : Void
  end

  # :nodoc:
  def self.message(buffer : Bytes) : String
    String.new(buffer.to_unsafe)
  end
end
