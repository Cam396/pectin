// Run from the repository root with xcrun swift tools/graphics/boot_logo.swift.
import AppKit

let source = URL(fileURLWithPath: "assets/pectin.svg")
let destination = URL(fileURLWithPath: "platform/bcm2712/pectin.rle")
let width = 336, height = 224

func fail(_ message: String) -> Never {
    fputs("boot_logo: \(message)\n", stderr)
    exit(1)
}

guard let image = NSImage(contentsOf: source), image.isValid,
      image.size.width * CGFloat(height) == image.size.height * CGFloat(width) else {
    fail("Expected a 3:2 image at \(source.path)")
}

// Draw into the same opaque BGRA layout used by the startup framebuffer.
var pixels = [UInt32](repeating: 0, count: width * height)
pixels.withUnsafeMutableBytes { bytes in
    guard let space = CGColorSpace(name: CGColorSpace.sRGB),
          let context = CGContext(data: bytes.baseAddress, width: width, height: height,
                                  bitsPerComponent: 8, bytesPerRow: width * 4, space: space,
                                  bitmapInfo: CGBitmapInfo.byteOrder32Little.rawValue |
                                              CGImageAlphaInfo.premultipliedFirst.rawValue) else {
        fail("Cannot create the boot framebuffer")
    }
    NSGraphicsContext.saveGraphicsState()
    defer { NSGraphicsContext.restoreGraphicsState() }
    NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: false)
    image.draw(in: NSRect(x: 0, y: 0, width: width, height: height))
}

// Keep the fruit colors intact. Rounding grayscale edges to the nearest
// multiple of three costs at most one shade and leaves room in the 8-bit palette.
for i in pixels.indices {
    let pixel = pixels[i]
    guard pixel >> 24 == 255 else { fail("The boot artwork must be opaque") }
    let gray = pixel & 0xff
    if pixel & 0xffffff == gray * 0x010101 {
        pixels[i] = 0xff000000 | ((gray + 1) / 3 * 3) * 0x010101
    }
}

// The decoder in kernel/pack.py reads (count, palette index) pairs across
// row boundaries. A zero count terminates the stream.
var palette = [UInt32]()
var runs = Data()
var start = 0
while start < pixels.count {
    let color = pixels[start]
    let index = palette.firstIndex(of: color) ?? palette.count
    guard index < 256 else { fail("Boot artwork exceeds 256 colors") }
    if index == palette.count { palette.append(color) }
    var end = start + 1
    while end < pixels.count && end - start < 255 && pixels[end] == color { end += 1 }
    runs.append(UInt8(end - start))
    runs.append(UInt8(index))
    start = end
}
guard palette.count > 1 else { fail("The boot artwork is blank") }
runs.append(0)

let header = [width, height, palette.count, 0].map { UInt16($0).littleEndian }
var output = header.withUnsafeBytes { Data($0) }
palette.withUnsafeBytes { output.append(contentsOf: $0) }
output.append(runs)
try output.write(to: destination, options: .atomic)
