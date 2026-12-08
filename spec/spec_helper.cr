require "spec"
require "../src/mediautil"

FIXTURES = Path[__DIR__, "fixtures"]

def fixture(name : String) : String
  (FIXTURES / name).to_s
end

# Returns the RGBA of the pixel at *x*, *y* of *pixels* in a *width*-wide image.
def pixel(pixels : Bytes, width : Int32, x : Int32, y : Int32) : {UInt8, UInt8, UInt8, UInt8}
  i = (y * width + x) * 4
  {pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]}
end

# Returns which of red, lime, blue and white *rgba* is closest to.
def color_name(rgba) : Symbol
  r, g, b, _ = rgba
  if r > 160 && g > 160 && b > 160
    :white
  elsif r > g && r > b
    :red
  elsif g > b
    :lime
  else
    :blue
  end
end

# Waits until *block* returns true.
def wait(limit : Time::Span = 2.seconds, &) : Nil
  deadline = Time.instant + limit
  until yield
    raise "timed out" if Time.instant > deadline
    sleep 5.milliseconds
  end
end
