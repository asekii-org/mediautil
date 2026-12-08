require "./mediautil/lib"
require "./mediautil/info"
require "./mediautil/image"
require "./mediautil/dmabuf"
require "./mediautil/player"

# Decodes images, animations and video with FFmpeg and plays sound through
# PipeWire, handing out frames as RGBA bytes or GPU dma-bufs.
module MediaUtil
  VERSION = {{ `shards version "#{__DIR__}"`.chomp.stringify }}
end
