require "./spec_helper"

describe MediaUtil do
  it "probes a file" do
    info = MediaUtil.probe(fixture("clip.webm"))
    info.video?.should be_true
    info.audio?.should be_true
    {info.width, info.height}.should eq({64, 32})
    info.fps.should be_close(20.0, 0.01)
    info.duration.total_seconds.should be_close(1.0, 0.05)
    info.sample_rate.should eq(48000)
    info.channels.should eq(2)
  end

  it "raises on what is no media" do
    expect_raises(MediaUtil::Error) { MediaUtil.probe(fixture("missing.webm")) }
    expect_raises(MediaUtil::Error) { MediaUtil.probe(__FILE__) }
  end
end

describe MediaUtil::Image do
  it "reads a still" do
    image = MediaUtil::Image.read(fixture("still.jpg"))
    image.animated?.should be_false
    {image.width, image.height}.should eq({8, 8})
    color_name(pixel(image.frames[0].pixels, 8, 4, 4)).should eq(:red)
    image.index_at(5.seconds).should eq(0)
  end

  {"anim.gif", "anim.png"}.each do |name|
    it "reads the frames and delays of #{name}" do
      image = MediaUtil::Image.read(fixture(name))
      image.animated?.should be_true
      image.frames.size.should eq(3)
      image.frames.map { |f| color_name(pixel(f.pixels, 8, 4, 4)) }.should eq([:red, :lime, :blue])
      image.frames.each(&.delay.total_milliseconds.should(be_close(200, 1)))
      image.duration.total_milliseconds.should be_close(600, 3)
      pixel(image.frames[0].pixels, 8, 0, 0)[3].should eq(255)
    end
  end

  it "finds the frame at a time" do
    image = MediaUtil::Image.read(fixture("anim.gif"))
    image.index_at(0.milliseconds).should eq(0)
    image.index_at(199.milliseconds).should eq(0)
    image.index_at(200.milliseconds).should eq(1)
    image.index_at(450.milliseconds).should eq(2)
    image.index_at(650.milliseconds).should eq(0)
    image.index_at(650.milliseconds, loop: false).should eq(2)
    color_name(pixel(image.frame_at(450.milliseconds).pixels, 8, 4, 4)).should eq(:blue)
  end

  it "reads the first frames of a video" do
    image = MediaUtil::Image.read(fixture("clip.webm"))
    image.frames.size.should eq(20)
    image.frames[0].delay.total_milliseconds.should be_close(50, 1)
    color_name(pixel(image.frames[0].pixels, 64, 32, 16)).should eq(:red)
    color_name(pixel(image.frames[19].pixels, 64, 32, 16)).should eq(:white)
  end

  it "raises on what holds no picture" do
    expect_raises(MediaUtil::Error) { MediaUtil::Image.read(__FILE__) }
  end
end

describe MediaUtil::Player do
  it "hands out frames on the wall clock without audio" do
    player = MediaUtil::Player.new(fixture("clip.webm"), audio: false, hardware: false)
    pixels = Bytes.new(64 * 32 * 4)
    begin
      player.audio?.should be_false
      player.hardware?.should be_false
      wait { !player.frame(pixels).nil? }
      color_name(pixel(pixels, 64, 32, 16)).should eq(:red)
      player.frame(pixels).should be_nil

      player.seek(600.milliseconds)
      wait { player.frame(pixels).is_a?(Bytes) }
      color_name(pixel(pixels, 64, 32, 16)).should eq(:blue)
      player.position.total_milliseconds.should be_close(600, 1)
      player.ended?.should be_false
    ensure
      player.close
    end
    player.open?.should be_false
    player.ended?.should be_true
    player.frame(pixels).should be_nil
  end

  it "plays to the end" do
    player = MediaUtil::Player.new(fixture("clip.webm"), audio: false, hardware: false)
    pixels = Bytes.new(64 * 32 * 4)
    player.seek(900.milliseconds)
    player.play
    player.playing?.should be_true
    wait(3.seconds) do
      player.frame(pixels)
      player.ended?
    end
    color_name(pixel(pixels, 64, 32, 16)).should eq(:white)
    player.close
  end

  it "rejects a buffer too small for a frame" do
    player = MediaUtil::Player.new(fixture("clip.webm"), audio: false, hardware: false)
    expect_raises(ArgumentError, "frame: 4 bytes, need 8192") { player.frame(Bytes.new(4)) }
    player.close
  end

  it "hands decoded frames over as dma-bufs on the GPU" do
    player = MediaUtil::Player.new(fixture("clip.webm"), audio: false)
    begin
      next unless player.hardware?
      frame = nil
      wait { frame = player.frame(Bytes.new(64 * 32 * 4)) }
      buf = frame.should be_a(MediaUtil::Dmabuf)
      {buf.width, buf.height}.should eq({64, 32})
      buf.planes.should_not be_empty
    ensure
      player.close
    end
  end

  it "opens with audio" do
    player = MediaUtil::Player.new(fixture("clip.webm"))
    player.info.audio?.should be_true
    (player.audio? || !player.warning.nil?).should be_true
    player.close
  end
end
