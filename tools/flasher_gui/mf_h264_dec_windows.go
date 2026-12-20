//go:build windows

package main

import (
	"bytes"
	"fmt"
	"image"
	"image/jpeg"
	"runtime"
	"unsafe"
)

// Pure-Go Zero-CGO Windows Media Foundation H.264 Decoder (CLSID_CMSH264DecoderMFT).
// Decodes 1080p/720p Annex-B H.264 Access Units from Bambu X2D/H2D/X1C RTSPS :322
// into NV12 and downscales cleanly to 640x360 JPEG (~20-35 KB) for bambu_panel.epapp!

var (
	// CLSID_CMSH264DecoderMFT {62CE7E72-4C71-4D20-B15D-452831A87D9D}
	clsidH264DecMFT = guid{0x62CE7E72, 0x4C71, 0x4D20, [8]byte{0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}}
	// MF_MT_DEFAULT_STRIDE {644B4E48-1E02-4516-B0EB-C01CA9D49AC6}
	mfMTDefaultStride = guid{0x644B4E48, 0x1E02, 0x4516, [8]byte{0xB0, 0xEB, 0xC0, 0x1C, 0xA9, 0xD4, 0x9A, 0xC6}}
)

const (
	mfETransformStreamChange  = uint32(0xC00D6D61)
	mfETransformNeedMoreInput = uint32(0xC00D6D72)
	mfENotAccepting           = uint32(0xC00D36B5)
)

func mfGetUINT32(attr unsafe.Pointer, key *guid) (uint32, bool) {
	var v uint32
	if int32(comCall(attr, 7, uintptr(unsafe.Pointer(key)), uintptr(unsafe.Pointer(&v)))) >= 0 {
		return v, true
	}
	return 0, false
}

func mfGetUINT64(attr unsafe.Pointer, key *guid) (uint64, bool) {
	var v uint64
	if int32(comCall(attr, 8, uintptr(unsafe.Pointer(key)), uintptr(unsafe.Pointer(&v)))) >= 0 {
		return v, true
	}
	return 0, false
}

func mfGetGUID(attr unsafe.Pointer, key *guid) (guid, bool) {
	var v guid
	if int32(comCall(attr, 10, uintptr(unsafe.Pointer(key)), uintptr(unsafe.Pointer(&v)))) >= 0 {
		return v, true
	}
	return v, false
}

type MFH264Decoder struct {
	mft        unsafe.Pointer
	w, h       int
	stride     int
	outBufSize uint32
	provides   bool
	sampleIdx  int64
	comInited  bool
	mfStarted  bool
}

func NewMFH264Decoder() (*MFH264Decoder, error) {
	if err := modMfplat.Load(); err != nil {
		return nil, fmt.Errorf("mfplat.dll unavailable: %w", err)
	}
	d := &MFH264Decoder{}
	hr, _, _ := procCoInitializeEx.Call(0, 0)
	if int32(hr) >= 0 {
		d.comInited = true
	}
	hr, _, _ = procMFStartup.Call(0x00020070, 1)
	if int32(hr) < 0 {
		d.Close()
		return nil, fmt.Errorf("MFStartup failed: 0x%08X", uint32(hr))
	}
	d.mfStarted = true

	hr, _, _ = procCoCreateInstance.Call(
		uintptr(unsafe.Pointer(&clsidH264DecMFT)), 0, 1,
		uintptr(unsafe.Pointer(&iidIMFTransform)),
		uintptr(unsafe.Pointer(&d.mft)),
	)
	if int32(hr) < 0 || d.mft == nil {
		d.Close()
		return nil, fmt.Errorf("CoCreateInstance(H264DecoderMFT) failed: 0x%08X", uint32(hr))
	}

	// Enable MF_LOW_LATENCY (zero frame reorder buffering!) on decoder attributes (GetAttributes = vtbl 8)
	var decAttr unsafe.Pointer
	if int32(comCall(d.mft, 8, uintptr(unsafe.Pointer(&decAttr)))) >= 0 && decAttr != nil {
		mfSetUINT32(decAttr, &codecAPILowLatency, 1)
		comRelease(decAttr)
	}

	// Set input type: Video / H264
	var inType unsafe.Pointer
	if hr, _, _ := procMFCreateMediaType.Call(uintptr(unsafe.Pointer(&inType))); int32(hr) < 0 || inType == nil {
		d.Close()
		return nil, fmt.Errorf("MFCreateMediaType(in) failed")
	}
	mfSetGUID(inType, &mfMTMajorType, &mfMediaTypeVideo)
	mfSetGUID(inType, &mfMTSubtype, &mfVideoFormatH264)
	hr = comCall(d.mft, 15, 0, uintptr(inType), 0) // SetInputType
	comRelease(inType)
	if int32(hr) < 0 {
		d.Close()
		return nil, fmt.Errorf("H264Decoder SetInputType failed: 0x%08X", uint32(hr))
	}

	if err := d.selectNV12Output(); err != nil {
		d.Close()
		return nil, err
	}

	comCall(d.mft, 23, 0x10000000, 0) // MFT_MESSAGE_NOTIFY_BEGIN_STREAMING
	comCall(d.mft, 23, 0x10000003, 0) // MFT_MESSAGE_NOTIFY_START_OF_STREAM
	return d, nil
}

func (d *MFH264Decoder) selectNV12Output() error {
	for idx := uintptr(0); idx < 16; idx++ {
		var mt unsafe.Pointer
		// IMFTransform::GetOutputAvailableType = vtbl index 14
		hr := comCall(d.mft, 14, 0, idx, uintptr(unsafe.Pointer(&mt)))
		if int32(hr) < 0 || mt == nil {
			break
		}
		sub, ok := mfGetGUID(mt, &mfMTSubtype)
		if ok && sub == mfVideoFormatNV12 {
			// SetOutputType = index 16
			hr2 := comCall(d.mft, 16, 0, uintptr(mt), 0)
			if int32(hr2) >= 0 {
				d.readOutputMetrics(mt)
				comRelease(mt)
				var osi mftOutputStreamInfo
				// IMFTransform::GetOutputStreamInfo = vtbl index 7
				if comCall(d.mft, 7, 0, uintptr(unsafe.Pointer(&osi))) == 0 {
					d.outBufSize = osi.Size
					d.provides = (osi.Flags & 0x100) != 0
				}
				return nil
			}
		}
		comRelease(mt)
	}
	return fmt.Errorf("H264Decoder could not select NV12 output type")
}

func (d *MFH264Decoder) readOutputMetrics(mt unsafe.Pointer) {
	if fs, ok := mfGetUINT64(mt, &mfMTFrameSize); ok {
		d.w = int(fs >> 32)
		d.h = int(fs & 0xFFFFFFFF)
	}
	if st, ok := mfGetUINT32(mt, &mfMTDefaultStride); ok && int32(st) > 0 {
		d.stride = int(int32(st))
	} else {
		d.stride = d.w
	}
}

func (d *MFH264Decoder) Close() {
	if d.mft != nil {
		comCall(d.mft, 23, 0x10000004, 0)
		comCall(d.mft, 23, 0x10000001, 0)
	}
	comRelease(d.mft)
	d.mft = nil
	if d.mfStarted {
		procMFShutdown.Call()
		d.mfStarted = false
	}
	if d.comInited {
		procCoUninitialize.Call()
		d.comInited = false
	}
}

// DecodeAU feeds an Annex-B H.264 access unit into MF H.264 decoder and returns
// the decoded NV12 frame (if ready), along with (w, h, stride).
func (d *MFH264Decoder) DecodeAU(au []byte) (nv12 []byte, w, h, stride int, err error) {
	if len(au) == 0 {
		return nil, 0, 0, 0, nil
	}
	var inSample, inBuf unsafe.Pointer
	if hr, _, _ := procMFCreateSample.Call(uintptr(unsafe.Pointer(&inSample))); int32(hr) < 0 {
		return nil, 0, 0, 0, fmt.Errorf("MFCreateSample failed")
	}
	defer comRelease(inSample)

	if hr, _, _ := procMFCreateMemBuffer.Call(uintptr(len(au)), uintptr(unsafe.Pointer(&inBuf))); int32(hr) < 0 {
		return nil, 0, 0, 0, fmt.Errorf("MFCreateMemoryBuffer failed")
	}
	defer comRelease(inBuf)

	var pData *byte
	if int32(comCall(inBuf, 3, uintptr(unsafe.Pointer(&pData)), 0, 0)) < 0 || pData == nil {
		return nil, 0, 0, 0, fmt.Errorf("Lock inBuf failed")
	}
	copy(unsafe.Slice(pData, len(au)), au)
	comCall(inBuf, 4) // Unlock
	comCall(inBuf, 6, uintptr(len(au)))
	comCall(inSample, 42, uintptr(inBuf))
	comCall(inSample, 36, uintptr(d.sampleIdx*333333))
	comCall(inSample, 38, uintptr(333333))
	d.sampleIdx++

	// ProcessInput = index 24
	hr := comCall(d.mft, 24, 0, uintptr(inSample), 0)
	if int32(hr) < 0 && uint32(hr) != mfENotAccepting {
		return nil, 0, 0, 0, fmt.Errorf("Decoder ProcessInput failed: 0x%08X", uint32(hr))
	}
	runtime.KeepAlive(au)

	// Drain available output frames (handle dynamic stream change when SPS/PPS arrives)
	var latest []byte
	for iter := 0; iter < 4; iter++ {
		var outBuf mftOutputDataBuffer
		var allocSample, allocMem unsafe.Pointer
		if !d.provides {
			sz := d.outBufSize
			if sz < uint32(d.stride*d.h*3/2) {
				sz = uint32(d.stride * d.h * 3 / 2)
			}
			if sz < 64*1024 {
				sz = 3 * 1024 * 1024
			}
			procMFCreateSample.Call(uintptr(unsafe.Pointer(&allocSample)))
			procMFCreateMemBuffer.Call(uintptr(sz), uintptr(unsafe.Pointer(&allocMem)))
			if allocSample != nil && allocMem != nil {
				comCall(allocSample, 42, uintptr(allocMem))
			}
			outBuf.Sample = allocSample
		}

		var status uint32
		hrOut := comCall(d.mft, 25, 0, 1, uintptr(unsafe.Pointer(&outBuf)), uintptr(unsafe.Pointer(&status)))
		if uint32(hrOut) == mfETransformStreamChange || uint32(hrOut) == 0xC00D36B1 {
			comRelease(allocMem)
			comRelease(allocSample)
			if err := d.selectNV12Output(); err != nil {
				return nil, 0, 0, 0, err
			}
			continue
		}
		if uint32(hrOut) == mfETransformNeedMoreInput {
			comRelease(allocMem)
			comRelease(allocSample)
			break
		}
		if int32(hrOut) < 0 {
			comRelease(allocMem)
			comRelease(allocSample)
			return nil, d.w, d.h, d.stride, fmt.Errorf("ProcessOutput hr=0x%08X status=0x%X w=%d h=%d sz=%d", uint32(hrOut), status, d.w, d.h, d.outBufSize)
		}

		// Read current dimensions if not set yet
		if d.w == 0 || d.h == 0 {
			var curMT unsafe.Pointer
			if int32(comCall(d.mft, 18, 0, uintptr(unsafe.Pointer(&curMT)))) >= 0 && curMT != nil {
				d.readOutputMetrics(curMT)
				comRelease(curMT)
			}
		}

		if outBuf.Sample != nil {
			var flatBuf unsafe.Pointer
			if int32(comCall(outBuf.Sample, 41, uintptr(unsafe.Pointer(&flatBuf)))) >= 0 && flatBuf != nil {
				var ptr *byte
				var curLen uint32
				if int32(comCall(flatBuf, 3, uintptr(unsafe.Pointer(&ptr)), 0, uintptr(unsafe.Pointer(&curLen)))) >= 0 && ptr != nil && curLen > 0 {
					frame := make([]byte, curLen)
					copy(frame, unsafe.Slice(ptr, curLen))
					comCall(flatBuf, 4)
					latest = frame
				}
				comRelease(flatBuf)
			}
			if d.provides {
				comRelease(outBuf.Sample)
			}
		}
		comRelease(allocMem)
		comRelease(allocSample)
	}

	if latest == nil || d.w <= 0 || d.h <= 0 {
		return nil, d.w, d.h, d.stride, nil
	}
	return latest, d.w, d.h, d.stride, nil
}

// NV12ToResizedJPEG converts an NV12 frame into a crisp aspect-fit JPEG (e.g. 640x360).
func NV12ToResizedJPEG(nv12 []byte, srcW, srcH, stride, maxW, maxH, quality int) ([]byte, error) {
	if srcW <= 0 || srcH <= 0 || stride < srcW || len(nv12) < stride*srcH*3/2 {
		return nil, fmt.Errorf("invalid NV12 buffer (%dx%d stride=%d len=%d)", srcW, srcH, stride, len(nv12))
	}
	uvOff := stride * srcH
	// Some MF decoders pad UV plane to 16-line aligned height
	alignedH := (srcH + 15) &^ 15
	if len(nv12) >= stride*(alignedH+alignedH/2) && alignedH != srcH {
		uvOff = stride * alignedH
	}
	// Strip standard H.264 16px macroblock bottom padding (1920x1088 -> 1920x1080, 1280x736 -> 1280x720)
	// while preserving the real NV12 UV plane offset at stride*srcH.
	visH := srcH
	if srcW == 1920 && srcH == 1088 {
		visH = 1080
	} else if srcW == 1280 && srcH == 736 {
		visH = 720
	}

	dstW, dstH := srcW, visH
	if srcW > maxW || visH > maxH {
		if srcW*maxH >= maxW*visH {
			dstW = maxW
			dstH = (visH * maxW) / srcW
		} else {
			dstH = maxH
			dstW = (srcW * maxH) / visH
		}
	}
	if dstW < 16 {
		dstW = 16
	}
	if dstH < 16 {
		dstH = 16
	}

	img := image.NewRGBA(image.Rect(0, 0, dstW, dstH))
	pix := img.Pix
	for y := 0; y < dstH; y++ {
		sy := (y * visH) / dstH
		yRow := sy * stride
		uvRow := uvOff + (sy>>1)*stride
		dRow := y * img.Stride
		for x := 0; x < dstW; x++ {
			sx := (x * srcW) / dstW
			Y := int(nv12[yRow+sx]) - 16
			uvIdx := uvRow + (sx &^ 1)
			U := int(nv12[uvIdx]) - 128
			V := int(nv12[uvIdx+1]) - 128

			c := 298*Y + 128
			r := (c + 409*V) >> 8
			g := (c - 100*U - 208*V) >> 8
			b := (c + 516*U) >> 8
			if r < 0 {
				r = 0
			} else if r > 255 {
				r = 255
			}
			if g < 0 {
				g = 0
			} else if g > 255 {
				g = 255
			}
			if b < 0 {
				b = 0
			} else if b > 255 {
				b = 255
			}
			di := dRow + x*4
			pix[di] = byte(r)
			pix[di+1] = byte(g)
			pix[di+2] = byte(b)
			pix[di+3] = 255
		}
	}

	var out bytes.Buffer
	if quality <= 0 || quality > 95 {
		quality = 75
	}
	if err := jpeg.Encode(&out, img, &jpeg.Options{Quality: quality}); err != nil {
		return nil, err
	}
	return out.Bytes(), nil
}
