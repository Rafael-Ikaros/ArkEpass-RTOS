//go:build ignore

// gen_app_icons.go generates all application icons across Windows Desktop,
// embedded WebUI, and Android Companion from assets/icons/ep_manager_logo.png
// using only the Go standard library (zero external dependencies).
//
// Usage:
//   go run tools/gen_app_icons.go
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"math"
	"os"
	"path/filepath"
)

func main() {
	srcPath := flag.String("src", "assets/icons/ep_manager_logo.png", "source high-res transparent PNG logo")
	repoRoot := flag.String("root", ".", "repository root directory")
	flag.Parse()

	fullSrc := *srcPath
	if !filepath.IsAbs(fullSrc) {
		fullSrc = filepath.Join(*repoRoot, fullSrc)
	}

	rawImg, err := loadPNG(fullSrc)
	if err != nil {
		fatalf("load source logo %s: %v", fullSrc, err)
	}
	trimmed := cropToOpaqueBounds(rawImg, 12)
	tb := trimmed.Bounds()
	fmt.Printf("Loaded %s (%dx%d) -> trimmed opaque bounds (%dx%d)\n",
		*srcPath, rawImg.Bounds().Dx(), rawImg.Bounds().Dy(), tb.Dx(), tb.Dy())

	// 1. Windows multi-resolution .ico + COFF x86_64 .syso (RT_GROUP_ICON ID 2)
	winSizes := []int{16, 24, 32, 48, 64, 128, 256}
	winPayloads := make([]icoEntryData, 0, len(winSizes))
	for _, sz := range winSizes {
		im := renderContained(trimmed, sz, 0.94, color.NRGBA{0, 0, 0, 0})
		usePNG := sz >= 128
		payload, err := encodeIconPayload(im, usePNG)
		if err != nil {
			fatalf("encode win icon %dx%d: %v", sz, sz, err)
		}
		winPayloads = append(winPayloads, icoEntryData{size: sz, data: payload})
	}

	icoBytes := buildICO(winPayloads)
	icoPath := filepath.Join(*repoRoot, "tools", "flasher_gui", "appicon.ico")
	writeBytes(icoPath, icoBytes)

	sysoBytes := buildWindowsAMD64Syso(winPayloads, 2)
	sysoPath := filepath.Join(*repoRoot, "tools", "flasher_gui", "rsrc_windows_amd64.syso")
	writeBytes(sysoPath, sysoBytes)

	// 2. Embedded WebUI assets: logo.png (128x128) + favicon.ico (16/32/48)
	webuiDir := filepath.Join(*repoRoot, "tools", "flasher_gui", "core", "webui")
	webLogo := renderContained(trimmed, 128, 0.94, color.NRGBA{0, 0, 0, 0})
	writePNG(filepath.Join(webuiDir, "logo.png"), webLogo)

	favPayloads := make([]icoEntryData, 0, 3)
	for _, sz := range []int{16, 32, 48} {
		im := renderContained(trimmed, sz, 0.95, color.NRGBA{0, 0, 0, 0})
		payload, err := encodeIconPayload(im, false)
		if err != nil {
			fatalf("encode favicon %dx%d: %v", sz, sz, err)
		}
		favPayloads = append(favPayloads, icoEntryData{size: sz, data: payload})
	}
	writeBytes(filepath.Join(webuiDir, "favicon.ico"), buildICO(favPayloads))

	// 3. Android mipmap-* icons (legacy square, round, and adaptive foreground)
	resDir := filepath.Join(*repoRoot, "android", "app", "src", "main", "res")
	densities := []struct {
		name   string
		legacy int
		fg     int
	}{
		{"mdpi", 48, 108},
		{"hdpi", 72, 162},
		{"xhdpi", 96, 216},
		{"xxhdpi", 144, 324},
		{"xxxhdpi", 192, 432},
	}

	for _, d := range densities {
		dir := filepath.Join(resDir, "mipmap-"+d.name)
		// Adaptive foreground: keep strictly inside Android's 66/108 (61.1%) safe circle.
		fgImg := renderContained(trimmed, d.fg, 0.60, color.NRGBA{0, 0, 0, 0})
		writePNG(filepath.Join(dir, "ic_launcher_foreground.png"), fgImg)

		// Legacy rounded-square launcher icon with clean light tactical slate backing
		// so the dark navy pass stands out sharply on both dark and light wallpapers.
		sqImg := renderAndroidLegacyTile(trimmed, d.legacy, false)
		writePNG(filepath.Join(dir, "ic_launcher.png"), sqImg)

		// Legacy round launcher icon with circular mask + clean backing.
		rdImg := renderAndroidLegacyTile(trimmed, d.legacy, true)
		writePNG(filepath.Join(dir, "ic_launcher_round.png"), rdImg)
	}

	// 4. Android adaptive icon XMLs (API 26+) & clean tactical light-slate background drawable
	bgXML := `<?xml version="1.0" encoding="utf-8"?>
<shape xmlns:android="http://schemas.android.com/apk/res/android"
    android:shape="rectangle">
    <gradient
        android:type="linear"
        android:angle="135"
        android:startColor="#F8FAFC"
        android:centerColor="#EEF3F9"
        android:endColor="#DCE5F0" />
</shape>
`
	writeBytes(filepath.Join(resDir, "drawable", "ic_launcher_background.xml"), []byte(bgXML))

	adaptiveXML := `<?xml version="1.0" encoding="utf-8"?>
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@drawable/ic_launcher_background" />
    <foreground android:drawable="@mipmap/ic_launcher_foreground" />
</adaptive-icon>
`
	writeBytes(filepath.Join(resDir, "mipmap-anydpi-v26", "ic_launcher.xml"), []byte(adaptiveXML))
	writeBytes(filepath.Join(resDir, "mipmap-anydpi-v26", "ic_launcher_round.xml"), []byte(adaptiveXML))

	fmt.Println("All Windows, WebUI, and Android icon assets generated successfully.")
}

func loadPNG(path string) (*image.NRGBA, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	src, err := png.Decode(f)
	if err != nil {
		return nil, err
	}
	b := src.Bounds()
	dst := image.NewNRGBA(image.Rect(0, 0, b.Dx(), b.Dy()))
	for y := 0; y < b.Dy(); y++ {
		for x := 0; x < b.Dx(); x++ {
			dst.Set(x, y, color.NRGBAModel.Convert(src.At(b.Min.X+x, b.Min.Y+y)))
		}
	}
	return dst, nil
}

func cropToOpaqueBounds(src *image.NRGBA, alphaThresh uint8) *image.NRGBA {
	b := src.Bounds()
	minX, minY := b.Dx(), b.Dy()
	maxX, maxY := -1, -1
	for y := 0; y < b.Dy(); y++ {
		row := y * src.Stride
		for x := 0; x < b.Dx(); x++ {
			if src.Pix[row+x*4+3] > alphaThresh {
				if x < minX {
					minX = x
				}
				if x > maxX {
					maxX = x
				}
				if y < minY {
					minY = y
				}
				if y > maxY {
					maxY = y
				}
			}
		}
	}
	if maxX < minX || maxY < minY {
		return src
	}
	w := maxX - minX + 1
	h := maxY - minY + 1
	out := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		copy(out.Pix[y*out.Stride:y*out.Stride+w*4],
			src.Pix[(minY+y)*src.Stride+minX*4:(minY+y)*src.Stride+(minX+w)*4])
	}
	return out
}

func lanczos3(x float64) float64 {
	x = math.Abs(x)
	if x < 1e-9 {
		return 1.0
	}
	if x >= 3.0 {
		return 0.0
	}
	px := math.Pi * x
	return (math.Sin(px) / px) * (math.Sin(px/3.0) / (px / 3.0))
}

// resizeLanczos3 performs premultiplied-alpha separable Lanczos-3 resampling
// with downscale-adaptive support so 2048px -> 16px icons remain crisp and halo-free.
func resizeLanczos3(src *image.NRGBA, dstW, dstH int) *image.NRGBA {
	srcW := src.Bounds().Dx()
	srcH := src.Bounds().Dy()
	if dstW <= 0 {
		dstW = 1
	}
	if dstH <= 0 {
		dstH = 1
	}

	// Horizontal pass into float64 premultiplied buffer (dstW x srcH x 4)
	tmp := make([]float64, dstW*srcH*4)
	scaleX := float64(srcW) / float64(dstW)
	filterScaleX := scaleX
	if filterScaleX < 1.0 {
		filterScaleX = 1.0
	}
	radiusX := 3.0 * filterScaleX

	for dx := 0; dx < dstW; dx++ {
		cx := (float64(dx)+0.5)*scaleX - 0.5
		left := int(math.Floor(cx - radiusX))
		right := int(math.Ceil(cx + radiusX))
		if left < 0 {
			left = 0
		}
		if right >= srcW {
			right = srcW - 1
		}
		wSum := 0.0
		weights := make([]float64, right-left+1)
		for sx := left; sx <= right; sx++ {
			w := lanczos3((float64(sx) - cx) / filterScaleX)
			weights[sx-left] = w
			wSum += w
		}
		invW := 1.0
		if wSum != 0 {
			invW = 1.0 / wSum
		}
		for sy := 0; sy < srcH; sy++ {
			var pr, pg, pb, pa float64
			rowOff := sy * src.Stride
			for sx := left; sx <= right; sx++ {
				w := weights[sx-left] * invW
				off := rowOff + sx*4
				a := float64(src.Pix[off+3]) / 255.0
				pr += (float64(src.Pix[off+0]) / 255.0) * a * w
				pg += (float64(src.Pix[off+1]) / 255.0) * a * w
				pb += (float64(src.Pix[off+2]) / 255.0) * a * w
				pa += a * w
			}
			tOff := (sy*dstW + dx) * 4
			tmp[tOff+0] = pr
			tmp[tOff+1] = pg
			tmp[tOff+2] = pb
			tmp[tOff+3] = pa
		}
	}

	// Vertical pass
	dst := image.NewNRGBA(image.Rect(0, 0, dstW, dstH))
	scaleY := float64(srcH) / float64(dstH)
	filterScaleY := scaleY
	if filterScaleY < 1.0 {
		filterScaleY = 1.0
	}
	radiusY := 3.0 * filterScaleY

	for dy := 0; dy < dstH; dy++ {
		cy := (float64(dy)+0.5)*scaleY - 0.5
		top := int(math.Floor(cy - radiusY))
		bot := int(math.Ceil(cy + radiusY))
		if top < 0 {
			top = 0
		}
		if bot >= srcH {
			bot = srcH - 1
		}
		wSum := 0.0
		weights := make([]float64, bot-top+1)
		for sy := top; sy <= bot; sy++ {
			w := lanczos3((float64(sy) - cy) / filterScaleY)
			weights[sy-top] = w
			wSum += w
		}
		invW := 1.0
		if wSum != 0 {
			invW = 1.0 / wSum
		}
		for dx := 0; dx < dstW; dx++ {
			var pr, pg, pb, pa float64
			for sy := top; sy <= bot; sy++ {
				w := weights[sy-top] * invW
				tOff := (sy*dstW + dx) * 4
				pr += tmp[tOff+0] * w
				pg += tmp[tOff+1] * w
				pb += tmp[tOff+2] * w
				pa += tmp[tOff+3] * w
			}
			pa = clamp01(pa)
			var r, g, b float64
			if pa > 1e-6 {
				r = clamp01(pr / pa)
				g = clamp01(pg / pa)
				b = clamp01(pb / pa)
			}
			dOff := dy*dst.Stride + dx*4
			dst.Pix[dOff+0] = uint8(math.Round(r * 255.0))
			dst.Pix[dOff+1] = uint8(math.Round(g * 255.0))
			dst.Pix[dOff+2] = uint8(math.Round(b * 255.0))
			dst.Pix[dOff+3] = uint8(math.Round(pa * 255.0))
		}
	}
	return dst
}

func clamp01(v float64) float64 {
	if v < 0 {
		return 0
	}
	if v > 1 {
		return 1
	}
	return v
}

func renderContained(src *image.NRGBA, canvasSize int, fillRatio float64, bg color.NRGBA) *image.NRGBA {
	canvas := image.NewNRGBA(image.Rect(0, 0, canvasSize, canvasSize))
	if bg.A > 0 {
		for y := 0; y < canvasSize; y++ {
			for x := 0; x < canvasSize; x++ {
				canvas.SetNRGBA(x, y, bg)
			}
		}
	}

	sb := src.Bounds()
	maxDim := float64(canvasSize) * fillRatio
	scale := maxDim / float64(max(sb.Dx(), sb.Dy()))
	w := int(math.Round(float64(sb.Dx()) * scale))
	h := int(math.Round(float64(sb.Dy()) * scale))
	if w < 1 {
		w = 1
	}
	if h < 1 {
		h = 1
	}

	resized := resizeLanczos3(src, w, h)
	ox := (canvasSize - w) / 2
	oy := (canvasSize - h) / 2
	compositeOver(canvas, resized, ox, oy)
	return canvas
}

func renderAndroidLegacyTile(src *image.NRGBA, size int, circular bool) *image.NRGBA {
	// Render at 2x supersampling for silky anti-aliased shape edges
	ss := size * 2
	bg := image.NewNRGBA(image.Rect(0, 0, ss, ss))

	cx := float64(ss) / 2.0
	cy := float64(ss) / 2.0
	pad := float64(ss) * 0.04
	radius := float64(ss)*0.22 - pad*0.2
	circleR := float64(ss)/2.0 - pad

	for y := 0; y < ss; y++ {
		for x := 0; x < ss; x++ {
			px := float64(x) + 0.5
			py := float64(y) + 0.5
			var dist float64
			if circular {
				dist = math.Hypot(px-cx, py-cy) - circleR
			} else {
				// Signed distance to rounded rect
				half := float64(ss)/2.0 - pad - radius
				qx := math.Abs(px-cx) - half
				qy := math.Abs(py-cy) - half
				dist = math.Hypot(math.Max(qx, 0), math.Max(qy, 0)) + math.Min(math.Max(qx, qy), 0) - radius
			}
			// Anti-aliased coverage
			cov := clamp01(0.5 - dist)
			if cov <= 0 {
				continue
			}
			// Soft tactical light-slate diagonal gradient (#F8FAFC -> #DCE5F0)
			t := clamp01((px + py) / float64(2*ss))
			r := 248.0*(1-t) + 220.0*t
			g := 250.0*(1-t) + 229.0*t
			b := 252.0*(1-t) + 240.0*t
			// Subtle inner edge hairline
			if dist > -2.0 && dist <= 0.0 {
				r *= 0.92
				g *= 0.94
				b *= 0.97
			}
			bg.SetNRGBA(x, y, color.NRGBA{
				R: uint8(math.Round(r)),
				G: uint8(math.Round(g)),
				B: uint8(math.Round(b)),
				A: uint8(math.Round(cov * 255.0)),
			})
		}
	}

	fillRatio := 0.80
	if circular {
		fillRatio = 0.72
	}
	fg := renderContained(src, ss, fillRatio, color.NRGBA{0, 0, 0, 0})
	compositeOverMasked(bg, fg)
	return resizeLanczos3(bg, size, size)
}

func compositeOver(dst, src *image.NRGBA, ox, oy int) {
	sb := src.Bounds()
	db := dst.Bounds()
	for y := 0; y < sb.Dy(); y++ {
		dy := oy + y
		if dy < 0 || dy >= db.Dy() {
			continue
		}
		for x := 0; x < sb.Dx(); x++ {
			dx := ox + x
			if dx < 0 || dx >= db.Dx() {
				continue
			}
			sc := src.NRGBAAt(x, y)
			if sc.A == 0 {
				continue
			}
			dc := dst.NRGBAAt(dx, dy)
			dst.SetNRGBA(dx, dy, blendOver(dc, sc))
		}
	}
}

func compositeOverMasked(dst, src *image.NRGBA) {
	b := dst.Bounds()
	for y := 0; y < b.Dy(); y++ {
		for x := 0; x < b.Dx(); x++ {
			dc := dst.NRGBAAt(x, y)
			if dc.A == 0 {
				continue
			}
			sc := src.NRGBAAt(x, y)
			if sc.A == 0 {
				continue
			}
			blended := blendOver(dc, sc)
			blended.A = dc.A
			dst.SetNRGBA(x, y, blended)
		}
	}
}

func blendOver(dc, sc color.NRGBA) color.NRGBA {
	sa := float64(sc.A) / 255.0
	da := float64(dc.A) / 255.0
	outA := sa + da*(1.0-sa)
	if outA <= 1e-6 {
		return color.NRGBA{}
	}
	r := (float64(sc.R)*sa + float64(dc.R)*da*(1.0-sa)) / outA
	g := (float64(sc.G)*sa + float64(dc.G)*da*(1.0-sa)) / outA
	b := (float64(sc.B)*sa + float64(dc.B)*da*(1.0-sa)) / outA
	return color.NRGBA{
		R: uint8(math.Round(r)),
		G: uint8(math.Round(g)),
		B: uint8(math.Round(b)),
		A: uint8(math.Round(outA * 255.0)),
	}
}

type icoEntryData struct {
	size int
	data []byte
}

func encodeIconPayload(im *image.NRGBA, asPNG bool) ([]byte, error) {
	if asPNG {
		var buf bytes.Buffer
		enc := png.Encoder{CompressionLevel: png.BestCompression}
		if err := enc.Encode(&buf, im); err != nil {
			return nil, err
		}
		return buf.Bytes(), nil
	}
	return encodeIconDIB32(im), nil
}

// encodeIconDIB32 builds a 32-bit BGRA BITMAPINFOHEADER + XOR bitmap + 1bpp AND mask
// payload compatible with every Windows version and API (LoadImageW, Explorer, etc.).
func encodeIconDIB32(im *image.NRGBA) []byte {
	w := im.Bounds().Dx()
	h := im.Bounds().Dy()
	andStride := ((w + 31) / 32) * 4
	xorBytes := w * h * 4
	andBytes := andStride * h

	buf := make([]byte, 40+xorBytes+andBytes)
	binary.LittleEndian.PutUint32(buf[0:4], 40)                      // biSize
	binary.LittleEndian.PutUint32(buf[4:8], uint32(w))               // biWidth
	binary.LittleEndian.PutUint32(buf[8:12], uint32(h*2))            // biHeight (XOR + AND)
	binary.LittleEndian.PutUint16(buf[12:14], 1)                     // biPlanes
	binary.LittleEndian.PutUint16(buf[14:16], 32)                    // biBitCount
	binary.LittleEndian.PutUint32(buf[16:20], 0)                     // biCompression (BI_RGB)
	binary.LittleEndian.PutUint32(buf[20:24], uint32(xorBytes+andBytes))

	xorOff := 40
	andOff := 40 + xorBytes
	for y := 0; y < h; y++ {
		srcY := h - 1 - y // bottom-up
		for x := 0; x < w; x++ {
			c := im.NRGBAAt(x, srcY)
			p := xorOff + (y*w+x)*4
			buf[p+0] = c.B
			buf[p+1] = c.G
			buf[p+2] = c.R
			buf[p+3] = c.A
			if c.A == 0 {
				buf[andOff+y*andStride+(x/8)] |= 0x80 >> uint(x&7)
			}
		}
	}
	return buf
}

func buildICO(entries []icoEntryData) []byte {
	var buf bytes.Buffer
	// ICONDIR (6 bytes)
	_ = binary.Write(&buf, binary.LittleEndian, uint16(0))
	_ = binary.Write(&buf, binary.LittleEndian, uint16(1))
	_ = binary.Write(&buf, binary.LittleEndian, uint16(len(entries)))

	offset := uint32(6 + len(entries)*16)
	for _, e := range entries {
		dim := uint8(e.size)
		if e.size >= 256 {
			dim = 0
		}
		buf.WriteByte(dim) // bWidth
		buf.WriteByte(dim) // bHeight
		buf.WriteByte(0)   // bColorCount
		buf.WriteByte(0)   // bReserved
		_ = binary.Write(&buf, binary.LittleEndian, uint16(1))
		_ = binary.Write(&buf, binary.LittleEndian, uint16(32))
		_ = binary.Write(&buf, binary.LittleEndian, uint32(len(e.data)))
		_ = binary.Write(&buf, binary.LittleEndian, offset)
		offset += uint32(len(e.data))
	}
	for _, e := range entries {
		buf.Write(e.data)
	}
	return buf.Bytes()
}

// buildWindowsAMD64Syso builds a PE/COFF x86_64 object file (.syso) with a
// single .rsrc section containing RT_ICON (1..N) and RT_GROUP_ICON (groupID).
// Go automatically links *_windows_amd64.syso into Windows amd64 binaries.
func buildWindowsAMD64Syso(entries []icoEntryData, groupID uint16) []byte {
	n := len(entries)

	// Build GRPICONDIR payload (6 + 14*n bytes)
	var grp bytes.Buffer
	_ = binary.Write(&grp, binary.LittleEndian, uint16(0))
	_ = binary.Write(&grp, binary.LittleEndian, uint16(1))
	_ = binary.Write(&grp, binary.LittleEndian, uint16(n))
	for i, e := range entries {
		dim := uint8(e.size)
		if e.size >= 256 {
			dim = 0
		}
		grp.WriteByte(dim)
		grp.WriteByte(dim)
		grp.WriteByte(0)
		grp.WriteByte(0)
		_ = binary.Write(&grp, binary.LittleEndian, uint16(1))
		_ = binary.Write(&grp, binary.LittleEndian, uint16(32))
		_ = binary.Write(&grp, binary.LittleEndian, uint32(len(e.data)))
		_ = binary.Write(&grp, binary.LittleEndian, uint16(i+1)) // RT_ICON resource ID
	}
	grpBytes := grp.Bytes()

	// Layout of .rsrc section:
	//   1. Root dir (2 types: RT_ICON=3, RT_GROUP_ICON=14): 16 + 2*8 = 32 bytes
	//   2. Type=3 dir (n entries): 16 + n*8 bytes
	//   3. Type=14 dir (1 entry): 16 + 1*8 = 24 bytes
	//   4. Lang dirs (n + 1 dirs, 1 entry each): (n + 1) * 24 bytes
	//   5. Data entries (n + 1 entries): (n + 1) * 16 bytes
	//   6. Aligned payloads: n icon blobs + 1 group blob
	rootOff := uint32(0)
	iconTypeDirOff := rootOff + 16 + 2*8
	grpTypeDirOff := iconTypeDirOff + uint32(16+n*8)
	langDirsOff := grpTypeDirOff + uint32(16+8)
	dataEntriesOff := langDirsOff + uint32((n+1)*24)
	payloadsOff := dataEntriesOff + uint32((n+1)*16)

	var rsrc bytes.Buffer
	writeDirHeader := func(numID uint16) {
		_ = binary.Write(&rsrc, binary.LittleEndian, uint32(0)) // Characteristics
		_ = binary.Write(&rsrc, binary.LittleEndian, uint32(0)) // TimeDateStamp
		_ = binary.Write(&rsrc, binary.LittleEndian, uint16(0)) // MajorVersion
		_ = binary.Write(&rsrc, binary.LittleEndian, uint16(0)) // MinorVersion
		_ = binary.Write(&rsrc, binary.LittleEndian, uint16(0)) // NumberOfNamedEntries
		_ = binary.Write(&rsrc, binary.LittleEndian, numID)     // NumberOfIdEntries
	}
	writeDirEntry := func(id, offset uint32) {
		_ = binary.Write(&rsrc, binary.LittleEndian, id)
		_ = binary.Write(&rsrc, binary.LittleEndian, offset)
	}

	const isSubdir = uint32(0x80000000)

	// 1. Root dir (ascending IDs: 3 then 14)
	writeDirHeader(2)
	writeDirEntry(3, isSubdir|iconTypeDirOff)
	writeDirEntry(14, isSubdir|grpTypeDirOff)

	// 2. RT_ICON dir (IDs 1..n)
	writeDirHeader(uint16(n))
	for i := 0; i < n; i++ {
		writeDirEntry(uint32(i+1), isSubdir|(langDirsOff+uint32(i*24)))
	}

	// 3. RT_GROUP_ICON dir (single ID = groupID)
	writeDirHeader(1)
	writeDirEntry(uint32(groupID), isSubdir|(langDirsOff+uint32(n*24)))

	// 4. Language dirs (0x0409 en-US) pointing to IMAGE_RESOURCE_DATA_ENTRY
	for i := 0; i < n+1; i++ {
		writeDirHeader(1)
		writeDirEntry(0x0409, dataEntriesOff+uint32(i*16))
	}

	// Compute aligned payload offsets
	allPayloads := make([][]byte, 0, n+1)
	for _, e := range entries {
		allPayloads = append(allPayloads, e.data)
	}
	allPayloads = append(allPayloads, grpBytes)

	curOff := payloadsOff
	relocAddrs := make([]uint32, 0, n+1)
	for i, p := range allPayloads {
		entryOff := uint32(rsrc.Len())
		relocAddrs = append(relocAddrs, entryOff) // OffsetToData field offset inside .rsrc
		_ = binary.Write(&rsrc, binary.LittleEndian, curOff)
		_ = binary.Write(&rsrc, binary.LittleEndian, uint32(len(p)))
		_ = binary.Write(&rsrc, binary.LittleEndian, uint32(0)) // CodePage
		_ = binary.Write(&rsrc, binary.LittleEndian, uint32(0)) // Reserved
		_ = i
		curOff += uint32((len(p) + 3) &^ 3)
	}

	// 6. Write aligned payloads
	for _, p := range allPayloads {
		rsrc.Write(p)
		for rsrc.Len()%4 != 0 {
			rsrc.WriteByte(0)
		}
	}
	rsrcBytes := rsrc.Bytes()

	// Assemble COFF object file
	const (
		coffHeaderSize  = 20
		sectHeaderSize  = 40
		relocEntrySize  = 10
		machineAMD64    = 0x8664
		relAMD64Addr32N = 3 // IMAGE_REL_AMD64_ADDR32NB
	)
	rawDataPtr := uint32(coffHeaderSize + sectHeaderSize)
	relocPtr := rawDataPtr + uint32(len(rsrcBytes))
	symTablePtr := relocPtr + uint32(len(relocAddrs)*relocEntrySize)

	var obj bytes.Buffer
	// COFF File Header (20 bytes)
	_ = binary.Write(&obj, binary.LittleEndian, uint16(machineAMD64))
	_ = binary.Write(&obj, binary.LittleEndian, uint16(1))           // NumberOfSections
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0))           // TimeDateStamp
	_ = binary.Write(&obj, binary.LittleEndian, symTablePtr)         // PointerToSymbolTable
	_ = binary.Write(&obj, binary.LittleEndian, uint32(1))           // NumberOfSymbols
	_ = binary.Write(&obj, binary.LittleEndian, uint16(0))           // SizeOfOptionalHeader
	_ = binary.Write(&obj, binary.LittleEndian, uint16(0))           // Characteristics

	// Section Header ".rsrc" (40 bytes)
	obj.Write([]byte{'.', 'r', 's', 'r', 'c', 0, 0, 0})
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0))                  // VirtualSize
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0))                  // VirtualAddress
	_ = binary.Write(&obj, binary.LittleEndian, uint32(len(rsrcBytes)))     // SizeOfRawData
	_ = binary.Write(&obj, binary.LittleEndian, rawDataPtr)                 // PointerToRawData
	_ = binary.Write(&obj, binary.LittleEndian, relocPtr)                   // PointerToRelocations
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0))                  // PointerToLinenumbers
	_ = binary.Write(&obj, binary.LittleEndian, uint16(len(relocAddrs)))    // NumberOfRelocations
	_ = binary.Write(&obj, binary.LittleEndian, uint16(0))                  // NumberOfLinenumbers
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0x40000040))         // INITIALIZED_DATA | MEM_READ

	// Section raw data
	obj.Write(rsrcBytes)

	// Relocations
	for _, va := range relocAddrs {
		_ = binary.Write(&obj, binary.LittleEndian, va)
		_ = binary.Write(&obj, binary.LittleEndian, uint32(0))               // Symbol 0 (.rsrc)
		_ = binary.Write(&obj, binary.LittleEndian, uint16(relAMD64Addr32N)) // IMAGE_REL_AMD64_ADDR32NB
	}

	// Symbol Table (18 bytes: static section symbol ".rsrc")
	obj.Write([]byte{'.', 'r', 's', 'r', 'c', 0, 0, 0})
	_ = binary.Write(&obj, binary.LittleEndian, uint32(0)) // Value
	_ = binary.Write(&obj, binary.LittleEndian, int16(1))  // SectionNumber (1-based)
	_ = binary.Write(&obj, binary.LittleEndian, uint16(0)) // Type
	obj.WriteByte(3)                                       // StorageClass = IMAGE_SYM_CLASS_STATIC
	obj.WriteByte(0)                                       // NumberOfAuxSymbols

	// String Table (4-byte length = 4)
	_ = binary.Write(&obj, binary.LittleEndian, uint32(4))

	return obj.Bytes()
}

func writePNG(path string, im image.Image) {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		fatalf("mkdir %s: %v", filepath.Dir(path), err)
	}
	var buf bytes.Buffer
	enc := png.Encoder{CompressionLevel: png.BestCompression}
	if err := enc.Encode(&buf, im); err != nil {
		fatalf("encode png %s: %v", path, err)
	}
	if err := os.WriteFile(path, buf.Bytes(), 0o644); err != nil {
		fatalf("write %s: %v", path, err)
	}
	fmt.Printf("  wrote %-62s (%d B)\n", path, buf.Len())
}

func writeBytes(path string, data []byte) {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		fatalf("mkdir %s: %v", filepath.Dir(path), err)
	}
	if err := os.WriteFile(path, data, 0o644); err != nil {
		fatalf("write %s: %v", path, err)
	}
	fmt.Printf("  wrote %-62s (%d B)\n", path, len(data))
}

func fatalf(format string, args ...any) {
	fmt.Fprintf(os.Stderr, "gen_app_icons: "+format+"\n", args...)
	os.Exit(1)
}
