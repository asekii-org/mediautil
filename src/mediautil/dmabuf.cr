module MediaUtil
  # A video frame decoded on the GPU, handed over as Linux dma-buf
  # descriptors to import into a graphics API without a copy.
  #
  # The descriptors belong to the `Player` that returned the buffer: they
  # stay open until it hands out three more GPU frames or closes. Import
  # them before then and do not close them.
  struct Dmabuf
    # The modifier that says none is given: the driver's default layout.
    INVALID_MODIFIER = 0x00ffffffffffffff_u64
    # The modifier of a plain row-by-row layout.
    LINEAR_MODIFIER = 0_u64

    # One plane: its descriptor, and its offset and row stride in bytes.
    record Plane, fd : Int32, offset : UInt32, stride : UInt32

    # How YUV buffers (NV12, P010) turn into RGB.
    enum Matrix : Int32
      BT601
      BT709
      BT2020
    end

    # Returns the DRM fourcc of the pixel format, such as `NV12`.
    getter fourcc : UInt32
    getter width : Int32
    getter height : Int32
    getter planes : Array(Plane)
    # Returns the DRM format modifier of the layout.
    getter modifier : UInt64
    getter matrix : Matrix
    # Returns true when YUV values use the full range, false for video range.
    getter? full_range : Bool

    # :nodoc:
    def initialize(buf : LibMedia::Dmabuf)
      @fourcc = buf.fourcc
      @width = buf.width
      @height = buf.height
      @planes = Array(Plane).new(buf.planes) { |i| Plane.new(buf.fd[i], buf.offset[i], buf.pitch[i]) }
      @modifier = buf.modifier
      @matrix = Matrix.from_value?(buf.matrix) || Matrix::BT709
      @full_range = buf.full_range != 0
    end
  end
end
