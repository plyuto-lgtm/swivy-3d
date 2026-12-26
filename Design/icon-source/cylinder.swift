// Draws the icon's cylinder as a real rounded solid, so faces and edges are clean.
// Colors come from the Nano Banana artwork, smoothed to a fitted gradient.
// usage: cylinder <artwork.png> <out.png> [top edge radius] [bottom edge radius]
import CoreGraphics
import Foundation
import ImageIO
import simd

typealias V3 = SIMD3<Double>
let args = CommandLine.arguments
let N = 1024
let src = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(URL(fileURLWithPath: args[1]) as CFURL, nil)!, 0, nil)!
let space = src.colorSpace!
var px = [UInt8](repeating: 0, count: N * N * 4)
CGContext(data: &px, width: N, height: N, bitsPerComponent: 8, bytesPerRow: N * 4, space: space,
          bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!.draw(src, in: CGRect(x: 0, y: 0, width: N, height: N))
func art(_ x: Int, _ y: Int) -> V3 { let i = (y * N + x) * 4; return V3(Double(px[i]), Double(px[i + 1]), Double(px[i + 2])) / 255 }

// Silhouette of the artwork: ellipse 273 x 153, top center (474,301), bottom center (474,662).
let cx = 474.0, R = 273.0, ry = 153.0, topY = 301.0, botY = 662.0
let sinE = ry / R, cosE = (1 - sinE * sinE).squareRoot()
let fil = args.count > 3 ? Double(args[3])! : 72.0, filB = args.count > 4 ? Double(args[4])! : 64.0

// Smooth 2D polynomial fitted to the artwork's colors.
struct Fit {
    let deg: Int; var c: [V3] = []
    func basis(_ x: Double, _ y: Double) -> [Double] {
        let u = (x - 474) / 273, v = (y - 480) / 335
        var b: [Double] = []
        for i in 0...deg { for j in 0...(deg - i) { b.append(pow(u, Double(i)) * pow(v, Double(j))) } }
        return b
    }
    init(deg: Int, _ pts: [(Double, Double, V3)]) {
        self.deg = deg
        let n = basis(0, 0).count
        var A = [[Double]](repeating: [Double](repeating: 0, count: n + 3), count: n)
        for (x, y, col) in pts {
            let b = basis(x, y)
            for i in 0..<n { for j in 0..<n { A[i][j] += b[i] * b[j] }; for k in 0..<3 { A[i][n + k] += b[i] * col[k] } }
        }
        for i in 0..<n { A[i][i] += 1e-4 * Double(pts.count) / 100 }
        for i in 0..<n {
            let p = (i..<n).max { abs(A[$0][i]) < abs(A[$1][i]) }!; A.swapAt(i, p)
            for r in 0..<n where r != i { let f = A[r][i] / A[i][i]; for k in i..<(n + 3) { A[r][k] -= f * A[i][k] } }
        }
        c = (0..<n).map { i in V3(A[i][n], A[i][n + 1], A[i][n + 2]) / A[i][i] }
    }
    func callAsFunction(_ x: Double, _ y: Double) -> V3 { var s = V3(); for (b, k) in zip(basis(x, y), c) { s += b * k }; return s }
}
var side: [(Double, Double, V3)] = [], top: [(Double, Double, V3)] = []
for y in stride(from: 150, to: 815, by: 5) { for x in stride(from: 205, to: 745, by: 5) {
    guard px[(y * N + x) * 4 + 3] == 255 else { continue }
    let u = (Double(x) - cx) / R, arc = ry * (1 - u * u).squareRoot()
    if Double(y) > topY + arc + 8 { side.append((Double(x), Double(y), art(x, y))) }
    let e = pow(u / 0.86, 2) + pow((Double(y) - 268) / 112, 2)
    if e < 1 { top.append((Double(x), Double(y), art(x, y))) }
} }
let S = Fit(deg: 5, side), T = Fit(deg: 2, top)
var err = 0.0; for (x, y, c) in side { err += simd_length(S(x, y) - c) }
print("side fit error", err / Double(side.count) * 255, "points", side.count, top.count)

// Rounded solid, orthographic camera looking down at the artwork's angle.
// World: z up, y toward the viewer. Top face at z = 0.
let grow = cosE + sinE - 1                         // a round edge pulls the outline in by this much; push it back
let rise = fil * grow
let H = (botY - topY + rise + filB * grow) / cosE
func sdf(_ p: V3) -> Double {
    let r = (p.x * p.x + p.y * p.y).squareRoot()
    let f = p.z > -H / 2 ? fil : filB
    let dx = r - (R - f), dz = abs(p.z + H / 2) - (H / 2 - f)
    let ox = max(dx, 0), oz = max(dz, 0)
    return (ox * ox + oz * oz).squareRoot() + min(max(dx, dz), 0) - f
}
let ray = V3(0, -cosE, -sinE), up = V3(0, -sinE, cosE)
func smooth(_ a: Double, _ b: Double, _ x: Double) -> Double { let t = min(max((x - a) / (b - a), 0), 1); return t * t * (3 - 2 * t) }
func lin(_ c: V3) -> V3 { V3(pow(max(c.x, 0), 2.2), pow(max(c.y, 0), 2.2), pow(max(c.z, 0), 2.2)) }
func gam(_ c: V3) -> V3 { V3(pow(max(c.x, 0), 1 / 2.2), pow(max(c.y, 0), 1 / 2.2), pow(max(c.z, 0), 1 / 2.2)) }

let shine = 0.20 * pow(16 / fil, 0.45)             // rounder edge, softer and relatively thinner light
func shade(_ sx: Double, _ sy: Double) -> V3? {
    let o = V3(sx - cx, 0, 0) - up * (sy - (topY - rise)) - ray * 900
    var t = 0.0
    for _ in 0..<600 {
        let d = sdf(o + ray * t)
        if d < 0.004 { break }
        t += d
        if t > 2400 { return nil }
    }
    let p = o + ray * t
    guard sdf(p) < 0.05 else { return nil }
    let r = max((p.x * p.x + p.y * p.y).squareRoot(), 1e-9)
    // a: 0 on the flat top, 1 on the side; turns evenly around the rounded edge
    let nr = max(r - (R - fil), 0), nz = max(p.z + fil, 0)
    let a = nz <= 0 ? 1 : (nr <= 0 ? 0 : atan2(nr, nz) / (.pi / 2))
    let az = p.x / r                                   // -1 left, 0 front, 1 right
    let front = p.y / r
    let topC = lin(T(sx, sy)), sideC = lin(S(sx, max(sy, topY + ry * max(1 - pow((sx - cx) / R, 2), 0).squareRoot())))
    var c = topC + (sideC - topC) * smooth(0.12, 0.95, a)
    // light caught by the edge: lilac at the left front, blue at the right, thin at the back
    let lilac = V3(0.93, 0.80, 1.0), blue = V3(0.42, 0.70, 1.0)
    let w = smooth(-0.35, 0.75, az)
    let glow = (0.62 * exp(-pow((a - 0.46) / shine, 2)) + 0.42 * exp(-pow((a - 0.50) / 0.30, 2))) * smooth(0, 0.30, a) * (0.56 * (1 - w) + 0.38 * w) * (front > 0 ? 1 : 0.55 + 0.45 * smooth(-1, 0, front))
    let g = lin(lilac + (blue - lilac) * w)
    c = c + (g - c) * glow
    // the round bottom edge turns away from the light: a little deeper color
    let below = p.z + H - filB
    if below < 0 {
        let q = atan2(-below, max(r - (R - filB), 1e-6)) / (.pi / 2)
        c = c * (V3(1, 1, 1) - V3(0.05, 0.26, 0.10) * smooth(0, 0.75, q))
    }
    return gam(simd_clamp(c, V3(repeating: 0), V3(repeating: 1)))
}

let ss = 4
var out = [UInt8](repeating: 0, count: N * N * 4)
out.withUnsafeMutableBufferPointer { buf in
    nonisolated(unsafe) let b = buf
    DispatchQueue.concurrentPerform(iterations: N) { y in
        var rng = SystemRandomNumberGenerator()
        guard y > 120, y < 830 else { return }
        for x in 190..<760 {
            var s = V3(), n = 0.0
            for j in 0..<ss { for i in 0..<ss {
                if let c = shade(Double(x) + (Double(i) + 0.5) / Double(ss), Double(y) + (Double(j) + 0.5) / Double(ss)) { s += c; n += 1 }
            } }
            guard n > 0 else { continue }
            let al = n / Double(ss * ss)
            for k in 0..<3 {                           // tiny dither: no color bands
                let v = s[k] / n * al * 255 + Double.random(in: -0.5...0.5, using: &rng)
                b[(y * N + x) * 4 + k] = UInt8(min(max(v.rounded(), 0), (al * 255).rounded()))
            }
            b[(y * N + x) * 4 + 3] = UInt8((al * 255).rounded())
        }
    }
}
let img = CGContext(data: &out, width: N, height: N, bitsPerComponent: 8, bytesPerRow: N * 4, space: space,
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!.makeImage()!
let dst = CGImageDestinationCreateWithURL(URL(fileURLWithPath: args[2]) as CFURL, "public.png" as CFString, 1, nil)!
CGImageDestinationAddImage(dst, img, nil); CGImageDestinationFinalize(dst)
