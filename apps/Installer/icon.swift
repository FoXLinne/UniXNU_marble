import AppKit
for size in [120,180] {
    let bitmap = NSBitmapImageRep(bitmapDataPlanes:nil,pixelsWide:size,pixelsHigh:size,bitsPerSample:8,samplesPerPixel:4,hasAlpha:true,isPlanar:false,colorSpaceName:.deviceRGB,bytesPerRow:0,bitsPerPixel:0)!
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep:bitmap)
    let c = NSGraphicsContext.current!.cgContext
    c.scaleBy(x:CGFloat(size)/120,y:CGFloat(size)/120)
    let gradient = CGGradient(colorsSpace:CGColorSpaceCreateDeviceRGB(),colors:[CGColor(red:0.45,green:0.38,blue:1,alpha:1),CGColor(red:0.17,green:0.12,blue:0.68,alpha:1)] as CFArray,locations:[0,1])!
    c.drawLinearGradient(gradient,start:CGPoint(x:20,y:120),end:CGPoint(x:100,y:0),options:[.drawsBeforeStartLocation,.drawsAfterEndLocation])
    c.setStrokeColor(CGColor(gray:1,alpha:1))
    c.setLineWidth(9); c.setLineCap(.round); c.setLineJoin(.round)
    func draw(_ pts:[CGPoint]) { c.addLines(between:pts);c.strokePath() }
    draw([CGPoint(x:60,y:93),CGPoint(x:60,y:49)])
    draw([CGPoint(x:42,y:66),CGPoint(x:60,y:48),CGPoint(x:78,y:66)])
    c.move(to:CGPoint(x:25,y:47));c.addLine(to:CGPoint(x:25,y:38))
    c.addQuadCurve(to:CGPoint(x:36,y:27),control:CGPoint(x:25,y:27))
    c.addLine(to:CGPoint(x:84,y:27));c.addQuadCurve(to:CGPoint(x:95,y:38),control:CGPoint(x:95,y:27))
    c.addLine(to:CGPoint(x:95,y:47));c.strokePath()
    try bitmap.representation(using:.png,properties:[:])!.write(to:URL(fileURLWithPath:CommandLine.arguments[1]+"/Icon@\(size/60)x.png"))
}
