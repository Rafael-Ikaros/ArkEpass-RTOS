package assetsync

import (
	"archive/zip"
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"strings"
	"time"

	"github.com/Rafael-Ikaros/ArkEpass-RTOS/deploy/mirror/internal/storeutil"
)

const (
	ffprobeTimeout      = 15 * time.Second
	ffmpegSingleTimeout = 5 * time.Minute
)

// MP4CodecInfo describes the detected video codec and F1C200s Cedrus hardware compatibility.
type MP4CodecInfo struct {
	Codec      string `json:"codec"`
	FourCC     string `json:"fourcc"`
	Width      int    `json:"width"`
	Height     int    `json:"height"`
	ProfileIDC int    `json:"profile_idc"`
	PixFmt     string `json:"pix_fmt,omitempty"`
	Compatible bool   `json:"compatible"`
	Reason     string `json:"reason"`
}

var mp4ContainerBoxes = map[string]bool{
	"moov": true,
	"trak": true,
	"mdia": true,
	"minf": true,
	"stbl": true,
	"edts": true,
	"dinf": true,
}

var mp4VideoFourCCs = map[string]string{
	"avc1": "h264",
	"avc3": "h264",
	"hvc1": "hevc",
	"hev1": "hevc",
	"av01": "av1",
	"vp09": "vp9",
	"vp08": "vp8",
	"mp4v": "mpeg4",
	"mjpg": "mjpeg",
	"jpeg": "mjpeg",
}

func isH264High10Profile(profileIDC int) bool {
	return profileIDC == 110 || profileIDC == 122 || profileIDC == 244
}

func iterMP4Boxes(data []byte, start, end int, fn func(boxType string, payloadStart, payloadEnd int) bool) bool {
	pos := start
	for pos+8 <= end {
		size32 := binary.BigEndian.Uint32(data[pos : pos+4])
		boxType := string(data[pos+4 : pos+8])
		hdr := 8
		var size uint64 = uint64(size32)
		if size32 == 1 {
			if pos+16 > end {
				break
			}
			size = binary.BigEndian.Uint64(data[pos+8 : pos+16])
			hdr = 16
		} else if size32 == 0 {
			size = uint64(end - pos)
		}
		if size < uint64(hdr) || size > uint64(end-pos) {
			break
		}
		boxEnd := pos + int(size)
		if fn(boxType, pos+hdr, boxEnd) {
			return true
		}
		pos = boxEnd
	}
	return false
}

func parseSTSDVideoEntry(data []byte, start, end int) (MP4CodecInfo, bool) {
	if start+8 > end {
		return MP4CodecInfo{}, false
	}
	entryCount := binary.BigEndian.Uint32(data[start+4 : start+8])
	if entryCount > 32 {
		entryCount = 32
	}
	pos := start + 8
	for i := uint32(0); i < entryCount; i++ {
		if pos+8 > end {
			break
		}
		esize32 := binary.BigEndian.Uint32(data[pos : pos+4])
		fcc := strings.ToLower(string(data[pos+4 : pos+8]))
		ehdr := 8
		var esize uint64 = uint64(esize32)
		if esize32 == 1 {
			if pos+16 > end {
				break
			}
			esize = binary.BigEndian.Uint64(data[pos+8 : pos+16])
			ehdr = 16
		} else if esize32 == 0 {
			esize = uint64(end - pos)
		}
		if esize < uint64(ehdr) || esize > uint64(end-pos) {
			break
		}
		entryEnd := pos + int(esize)
		if codec, ok := mp4VideoFourCCs[fcc]; ok {
			width, height := 0, 0
			if pos+36 <= entryEnd {
				width = int(binary.BigEndian.Uint16(data[pos+32 : pos+34]))
				height = int(binary.BigEndian.Uint16(data[pos+34 : pos+36]))
			}
			profileIDC := 0
			is10Bit := false
			if (fcc == "avc1" || fcc == "avc3") && pos+86 <= entryEnd {
				iterMP4Boxes(data, pos+86, entryEnd, func(subType string, subS, subE int) bool {
					if subType == "avcC" && subS+2 <= subE {
						profileIDC = int(data[subS+1])
						if isH264High10Profile(profileIDC) {
							is10Bit = true
						}
						return true
					}
					return false
				})
			}
			if fcc == "avc1" || fcc == "avc3" {
				if is10Bit {
					return MP4CodecInfo{
						Codec:      codec,
						FourCC:     fcc,
						Width:      width,
						Height:     height,
						ProfileIDC: profileIDC,
						PixFmt:     "yuv420p10le",
						Compatible: false,
						Reason:     fmt.Sprintf("H.264 10-bit (profile_idc=%d) is unsupported by F1C200s", profileIDC),
					}, true
				}
				return MP4CodecInfo{
					Codec:      codec,
					FourCC:     fcc,
					Width:      width,
					Height:     height,
					ProfileIDC: profileIDC,
					PixFmt:     "yuv420p",
					Compatible: true,
					Reason:     "H.264 8-bit compatible",
				}, true
			}
			return MP4CodecInfo{
				Codec:      codec,
				FourCC:     fcc,
				Width:      width,
				Height:     height,
				Compatible: false,
				Reason:     fmt.Sprintf("unsupported video codec %s (%s)", strings.ToUpper(codec), fcc),
			}, true
		}
		pos = entryEnd
	}
	return MP4CodecInfo{}, false
}

// InspectMP4Bytes parses MP4 boxes in pure Go (supporting 32-bit and 64-bit box sizes)
// to detect video codec and 8-bit H.264 compatibility for Allwinner F1C200s Cedrus VPU.
func InspectMP4Bytes(data []byte) MP4CodecInfo {
	if len(data) < 16 {
		return MP4CodecInfo{
			Codec:      "unknown",
			Compatible: false,
			Reason:     "MP4 data too short",
		}
	}

	var found MP4CodecInfo
	var ok bool
	var walk func(start, end int) bool
	walk = func(start, end int) bool {
		return iterMP4Boxes(data, start, end, func(boxType string, payloadS, payloadE int) bool {
			if boxType == "stsd" {
				if info, hit := parseSTSDVideoEntry(data, payloadS, payloadE); hit {
					found = info
					ok = true
					return true
				}
			} else if mp4ContainerBoxes[boxType] {
				if walk(payloadS, payloadE) {
					return true
				}
			}
			return false
		})
	}
	walk(0, len(data))
	if ok {
		return found
	}

	// Fallback scan around stsd marker for non-standard MP4 containers.
	for i := 4; i+8 <= len(data); i++ {
		if data[i] == 's' && data[i+1] == 't' && data[i+2] == 's' && data[i+3] == 'd' {
			scanEnd := i + 512
			if scanEnd > len(data) {
				scanEnd = len(data)
			}
			for j := i + 8; j+4 <= scanEnd; j++ {
				fcc := strings.ToLower(string(data[j : j+4]))
				if codec, known := mp4VideoFourCCs[fcc]; known {
					compat := fcc == "avc1" || fcc == "avc3"
					reason := "H.264 8-bit compatible"
					if !compat {
						reason = fmt.Sprintf("unsupported video codec %s (%s)", strings.ToUpper(codec), fcc)
					}
					return MP4CodecInfo{
						Codec:      codec,
						FourCC:     fcc,
						Compatible: compat,
						Reason:     reason,
					}
				}
			}
		}
	}

	return MP4CodecInfo{
		Codec:      "unknown",
		Compatible: true,
		Reason:     "no incompatible video track detected",
	}
}

func resolveBinary(configured, name string) string {
	if s := strings.TrimSpace(configured); s != "" {
		return s
	}
	p, err := exec.LookPath(name)
	if err != nil {
		return ""
	}
	return p
}

func probeMP4WithFFprobe(ctx context.Context, mp4Path, ffprobeBin string) (MP4CodecInfo, bool) {
	if ffprobeBin == "" {
		return MP4CodecInfo{}, false
	}
	pCtx, cancel := context.WithTimeout(ctx, ffprobeTimeout)
	defer cancel()
	cmd := exec.CommandContext(
		pCtx,
		ffprobeBin,
		"-v", "error",
		"-select_streams", "v:0",
		"-show_entries", "stream=codec_name,codec_tag_string,width,height,pix_fmt",
		"-of", "json",
		mp4Path,
	)
	out, err := cmd.Output()
	if err != nil || len(out) == 0 {
		return MP4CodecInfo{}, false
	}
	var parsed struct {
		Streams []struct {
			CodecName      string `json:"codec_name"`
			CodecTagString string `json:"codec_tag_string"`
			Width          int    `json:"width"`
			Height         int    `json:"height"`
			PixFmt         string `json:"pix_fmt"`
		} `json:"streams"`
	}
	if err := json.Unmarshal(out, &parsed); err != nil || len(parsed.Streams) == 0 {
		return MP4CodecInfo{}, false
	}
	s0 := parsed.Streams[0]
	codec := strings.ToLower(strings.TrimSpace(s0.CodecName))
	fcc := strings.ToLower(strings.TrimSpace(s0.CodecTagString))
	if codec == "" {
		codec = fcc
	}
	if codec == "" {
		return MP4CodecInfo{}, false
	}
	pixFmt := strings.TrimSpace(s0.PixFmt)
	compat := (codec == "h264" || codec == "avc1" || codec == "avc3") && !strings.Contains(strings.ToLower(pixFmt), "10")
	reason := "H.264 8-bit compatible"
	if !compat {
		reason = fmt.Sprintf("unsupported video codec %s (pix_fmt=%s)", strings.ToUpper(codec), pixFmt)
	}
	return MP4CodecInfo{
		Codec:      codec,
		FourCC:     fcc,
		Width:      s0.Width,
		Height:     s0.Height,
		PixFmt:     pixFmt,
		Compatible: compat,
		Reason:     reason,
	}, true
}

func sanitizeZipMemberPath(raw string) (string, bool, error) {
	s := strings.ReplaceAll(raw, "\\", "/")
	if strings.HasPrefix(s, "__MACOSX/") || s == "__MACOSX" {
		return "", true, nil
	}
	if strings.HasPrefix(s, "/") {
		return "", false, fmt.Errorf("zip member has absolute path: %q", raw)
	}
	parts := strings.Split(s, "/")
	var cleanParts []string
	for _, seg := range parts {
		if seg == "" || seg == "." {
			continue
		}
		if seg == ".." {
			return "", false, fmt.Errorf("zip member escapes root: %q", raw)
		}
		if len(cleanParts) == 0 && strings.Contains(seg, ":") {
			return "", false, fmt.Errorf("zip member has drive prefix: %q", raw)
		}
		cleanParts = append(cleanParts, seg)
	}
	if len(cleanParts) == 0 {
		return "", true, nil
	}
	cleaned := path.Clean(strings.Join(cleanParts, "/"))
	if cleaned == "." || cleaned == ".." || strings.HasPrefix(cleaned, "../") {
		return "", false, fmt.Errorf("invalid zip member path: %q", raw)
	}
	return cleaned, false, nil
}

func readZipFileBytes(f *zip.File) ([]byte, error) {
	rc, err := f.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	return io.ReadAll(rc)
}

func appendUniqueCodec(list []string, codec string) []string {
	c := strings.ToLower(strings.TrimSpace(codec))
	if c == "" {
		return list
	}
	for _, existing := range list {
		if existing == c {
			return list
		}
	}
	return append(list, c)
}

// EnsureF1CCompatibleOperatorZip inspects all .mp4 files inside zipPath.
// If every .mp4 is already 8-bit H.264 (or there are no .mp4 files), it leaves zipPath untouched
// and returns transcoded=false. Otherwise it safely extracts to a temp directory, transcodes only
// incompatible .mp4 files to F1C200s-compatible 8-bit H.264 using ffmpeg, repacks all files
// preserving directory layout, and atomically replaces zipPath.
func EnsureF1CCompatibleOperatorZip(
	ctx context.Context,
	zipPath, ffmpegPath, ffprobePath string,
) (transcoded bool, servedSize int64, servedSHA256 string, detectedCodecs []string, err error) {
	if err := ctx.Err(); err != nil {
		return false, 0, "", nil, err
	}
	zr, err := zip.OpenReader(zipPath)
	if err != nil {
		return false, 0, "", nil, fmt.Errorf("open operator zip %s: %w", zipPath, err)
	}

	ffprobeBin := resolveBinary(ffprobePath, "ffprobe")

	type badMP4 struct {
		rel  string
		info MP4CodecInfo
	}
	var badList []badMP4
	var probeTmpDir string
	cleanupProbeTmp := func() {
		if probeTmpDir != "" {
			_ = os.RemoveAll(probeTmpDir)
		}
	}

	for idx, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		rel, skip, serr := sanitizeZipMemberPath(f.Name)
		if serr != nil {
			_ = zr.Close()
			cleanupProbeTmp()
			return false, 0, "", nil, serr
		}
		if skip || !strings.HasSuffix(strings.ToLower(rel), ".mp4") {
			continue
		}
		rawBytes, rerr := readZipFileBytes(f)
		if rerr != nil {
			_ = zr.Close()
			cleanupProbeTmp()
			return false, 0, "", nil, fmt.Errorf("read %s from zip: %w", rel, rerr)
		}
		var info MP4CodecInfo
		var probed bool
		if ffprobeBin != "" {
			if probeTmpDir == "" {
				probeTmpDir, _ = os.MkdirTemp("", "arkepass-probe-*")
			}
			if probeTmpDir != "" {
				probeFile := filepath.Join(probeTmpDir, fmt.Sprintf("v_%d.mp4", idx))
				if os.WriteFile(probeFile, rawBytes, 0o600) == nil {
					info, probed = probeMP4WithFFprobe(ctx, probeFile, ffprobeBin)
					_ = os.Remove(probeFile)
				}
			}
		}
		if !probed {
			info = InspectMP4Bytes(rawBytes)
		}
		detectedCodecs = appendUniqueCodec(detectedCodecs, info.Codec)
		if !info.Compatible {
			badList = append(badList, badMP4{rel: rel, info: info})
		}
	}
	cleanupProbeTmp()

	if len(badList) == 0 {
		_ = zr.Close()
		sz, sha, serr := storeutil.SHA256File(zipPath)
		if serr != nil {
			return false, 0, "", detectedCodecs, serr
		}
		return false, sz, sha, detectedCodecs, nil
	}

	ffmpegBin := resolveBinary(ffmpegPath, "ffmpeg")
	if ffmpegBin == "" {
		_ = zr.Close()
		return false, 0, "", detectedCodecs, errors.New("incompatible MP4 codec detected (e.g. HEVC/10-bit) and ffmpeg binary not found")
	}

	workDir, err := os.MkdirTemp("", "arkepass-transcode-*")
	if err != nil {
		_ = zr.Close()
		return false, 0, "", detectedCodecs, err
	}
	defer os.RemoveAll(workDir)

	extractRoot := filepath.Join(workDir, "extracted")
	if err := os.MkdirAll(extractRoot, 0o755); err != nil {
		_ = zr.Close()
		return false, 0, "", detectedCodecs, err
	}
	extractRootAbs, err := filepath.Abs(extractRoot)
	if err != nil {
		_ = zr.Close()
		return false, 0, "", detectedCodecs, err
	}

	var orderedFiles []string
	for _, f := range zr.File {
		if f.FileInfo().IsDir() {
			continue
		}
		rel, skip, serr := sanitizeZipMemberPath(f.Name)
		if serr != nil {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, serr
		}
		if skip {
			continue
		}
		dstPath := filepath.Join(extractRootAbs, filepath.FromSlash(rel))
		relCheck, rerr := filepath.Rel(extractRootAbs, dstPath)
		if rerr != nil || relCheck == ".." || strings.HasPrefix(relCheck, ".."+string(filepath.Separator)) {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, fmt.Errorf("zip slip blocked: %q", f.Name)
		}
		if err := os.MkdirAll(filepath.Dir(dstPath), 0o755); err != nil {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, err
		}
		rc, oerr := f.Open()
		if oerr != nil {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, oerr
		}
		outF, cerr := os.Create(dstPath)
		if cerr != nil {
			_ = rc.Close()
			_ = zr.Close()
			return false, 0, "", detectedCodecs, cerr
		}
		_, copyErr := io.Copy(outF, rc)
		closeOutErr := outF.Close()
		_ = rc.Close()
		if copyErr != nil {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, copyErr
		}
		if closeOutErr != nil {
			_ = zr.Close()
			return false, 0, "", detectedCodecs, closeOutErr
		}
		orderedFiles = append(orderedFiles, rel)
	}
	// Close input zip handle BEFORE repacking & atomic rename (required on Windows).
	_ = zr.Close()

	for idx, bad := range badList {
		if err := ctx.Err(); err != nil {
			return false, 0, "", detectedCodecs, err
		}
		srcMP4 := filepath.Join(extractRootAbs, filepath.FromSlash(bad.rel))
		dstMP4 := filepath.Join(workDir, fmt.Sprintf("transcoded_%d.mp4", idx))

		tCtx, cancel := context.WithTimeout(ctx, ffmpegSingleTimeout)
		cmd := exec.CommandContext(
			tCtx,
			ffmpegBin,
			"-y",
			"-i", srcMP4,
			"-an",
			"-c:v", "libx264",
			"-profile:v", "high",
			"-level", "4.1",
			"-pix_fmt", "yuv420p",
			"-vf", "scale='min(360,iw)':-2:force_original_aspect_ratio=decrease",
			"-crf", "20",
			"-preset", "fast",
			"-movflags", "+faststart",
			dstMP4,
		)
		outBytes, runErr := cmd.CombinedOutput()
		cancel()
		if runErr != nil {
			msg := strings.TrimSpace(string(outBytes))
			if len(msg) > 300 {
				msg = msg[len(msg)-300:]
			}
			return false, 0, "", detectedCodecs, fmt.Errorf("ffmpeg transcode %s failed: %w (%s)", bad.rel, runErr, msg)
		}
		st, statErr := os.Stat(dstMP4)
		if statErr != nil || st.Size() == 0 {
			return false, 0, "", detectedCodecs, fmt.Errorf("ffmpeg produced empty output for %s", bad.rel)
		}
		if err := os.Rename(dstMP4, srcMP4); err != nil {
			return false, 0, "", detectedCodecs, fmt.Errorf("replace transcoded mp4 %s: %w", bad.rel, err)
		}
	}

	tmpZip := zipPath + ".transcode.tmp"
	_ = os.Remove(tmpZip)
	outZipF, err := os.Create(tmpZip)
	if err != nil {
		return false, 0, "", detectedCodecs, err
	}
	zw := zip.NewWriter(outZipF)
	for _, rel := range orderedFiles {
		diskPath := filepath.Join(extractRootAbs, filepath.FromSlash(rel))
		st, serr := os.Stat(diskPath)
		if serr != nil || st.IsDir() {
			continue
		}
		hdr, herr := zip.FileInfoHeader(st)
		if herr != nil {
			_ = zw.Close()
			_ = outZipF.Close()
			_ = os.Remove(tmpZip)
			return false, 0, "", detectedCodecs, herr
		}
		hdr.Name = rel
		hdr.Method = zip.Deflate
		w, werr := zw.CreateHeader(hdr)
		if werr != nil {
			_ = zw.Close()
			_ = outZipF.Close()
			_ = os.Remove(tmpZip)
			return false, 0, "", detectedCodecs, werr
		}
		rf, rerr := os.Open(diskPath)
		if rerr != nil {
			_ = zw.Close()
			_ = outZipF.Close()
			_ = os.Remove(tmpZip)
			return false, 0, "", detectedCodecs, rerr
		}
		_, copyErr := io.Copy(w, rf)
		_ = rf.Close()
		if copyErr != nil {
			_ = zw.Close()
			_ = outZipF.Close()
			_ = os.Remove(tmpZip)
			return false, 0, "", detectedCodecs, copyErr
		}
	}
	if err := zw.Close(); err != nil {
		_ = outZipF.Close()
		_ = os.Remove(tmpZip)
		return false, 0, "", detectedCodecs, err
	}
	if err := outZipF.Close(); err != nil {
		_ = os.Remove(tmpZip)
		return false, 0, "", detectedCodecs, err
	}

	servedSize, servedSHA256, err = storeutil.SHA256File(tmpZip)
	if err != nil {
		_ = os.Remove(tmpZip)
		return false, 0, "", detectedCodecs, err
	}
	if err := os.Rename(tmpZip, zipPath); err != nil {
		_ = os.Remove(tmpZip)
		return false, 0, "", detectedCodecs, fmt.Errorf("atomic replace %s: %w", zipPath, err)
	}
	return true, servedSize, servedSHA256, detectedCodecs, nil
}
