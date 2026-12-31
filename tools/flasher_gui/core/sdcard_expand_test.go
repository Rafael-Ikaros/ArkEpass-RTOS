package core

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"
)

// sparseSectorDisk simulates a large (up to 128GB+) block device in RAM by storing
// only written non-zero sectors while recording every touched LBA range.
type sparseSectorDisk struct {
	totalSectors uint64
	pos          int64
	sectors      map[uint64][512]byte
	touchedBoot  bool
}

func newSparseSectorDisk(sizeBytes uint64) *sparseSectorDisk {
	return &sparseSectorDisk{
		totalSectors: sizeBytes / 512,
		sectors:      make(map[uint64][512]byte),
	}
}

func (d *sparseSectorDisk) Seek(offset int64, whence int) (int64, error) {
	var next int64
	switch whence {
	case io.SeekStart:
		next = offset
	case io.SeekCurrent:
		next = d.pos + offset
	case io.SeekEnd:
		next = int64(d.totalSectors*512) + offset
	default:
		return 0, errors.New("invalid whence")
	}
	if next < 0 || uint64(next) > d.totalSectors*512 {
		return 0, errors.New("seek out of bounds")
	}
	d.pos = next
	return next, nil
}

func (d *sparseSectorDisk) Write(p []byte) (int, error) {
	if d.pos%512 != 0 || len(p)%512 != 0 {
		return 0, errors.New("unaligned sector write")
	}
	startLBA := uint64(d.pos / 512)
	count := uint64(len(p) / 512)
	if startLBA+count > d.totalSectors {
		return 0, errors.New("write exceeds disk size")
	}
	var zero [512]byte
	for i := uint64(0); i < count; i++ {
		lba := startLBA + i
		if lba >= 1 && lba < epassSDFatStartSector {
			d.touchedBoot = true
		}
		chunk := p[i*512 : (i+1)*512]
		if bytes.Equal(chunk, zero[:]) {
			delete(d.sectors, lba)
		} else {
			var s [512]byte
			copy(s[:], chunk)
			d.sectors[lba] = s
		}
	}
	d.pos += int64(len(p))
	return len(p), nil
}

func makeArkEPassTestMBR(part1Sectors uint32) []byte {
	mbr := make([]byte, 512)
	// Put distinctive boot code bytes in 0..445 to confirm zero corruption
	for i := 0; i < 446; i++ {
		mbr[i] = byte((i*7 + 13) & 0xFF)
	}
	mbr[446+4] = 0x0C // FAT32 LBA
	binary.LittleEndian.PutUint32(mbr[446+8:446+12], epassSDFatStartSector)
	binary.LittleEndian.PutUint32(mbr[446+12:446+16], part1Sectors)
	mbr[510], mbr[511] = 0x55, 0xAA
	return mbr
}

func TestSDExpandPlanAcrossDiskSizesAndBootAreaPreserved(t *testing.T) {
	cases := []struct {
		name    string
		sizeGB  uint64
		wantSPC uint8
	}{
		{"4GB", 4, 8},
		{"32GB", 32, 32}, // 32 GiB - 12 MiB < 67,108,864 sectors -> spc=32
		{"64GB", 64, 64},
		{"128GB", 128, 64},
	}

	origMBR := makeArkEPassTestMBR(81920) // 40 MiB factory partition

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			diskBytes := tc.sizeGB * 1024 * 1024 * 1024
			plan, ok, err := BuildSDExpandPlan(origMBR, diskBytes, epassSDExpandSerial)
			if err != nil || !ok || plan == nil {
				t.Fatalf("BuildSDExpandPlan(%s) failed: ok=%v err=%v", tc.name, ok, err)
			}
			wantPartSecs := uint32(diskBytes/512 - epassSDFatStartSector)
			if plan.PartSectors != wantPartSecs {
				t.Fatalf("PartSectors=%d, want %d", plan.PartSectors, wantPartSecs)
			}
			if plan.SectorsPerCluster != tc.wantSPC {
				t.Fatalf("SPC=%d, want %d", plan.SectorsPerCluster, tc.wantSPC)
			}
			if plan.Clusters < epassSDFatMinClusters {
				t.Fatalf("Clusters=%d < %d", plan.Clusters, epassSDFatMinClusters)
			}
			if plan.ReservedSectors != 32 || plan.NumFATs != 2 {
				t.Fatalf("unexpected reserved=%d numFats=%d", plan.ReservedSectors, plan.NumFATs)
			}

			// Verify MBR preserved bytes 0..445 and 446+0..446+11 and 446+16..511
			if !bytes.Equal(plan.MBR[:446+12], origMBR[:446+12]) || !bytes.Equal(plan.MBR[446+16:], origMBR[446+16:]) {
				t.Fatalf("MBR modified outside Partition 1 sector count")
			}
			if binary.LittleEndian.Uint32(plan.MBR[446+12:446+16]) != wantPartSecs {
				t.Fatalf("MBR partition 1 sector count mismatch")
			}

			// Apply to sparse virtual disk seeded with sentinel boot sectors in LBA 1..24575
			disk := newSparseSectorDisk(diskBytes)
			var splSec, blSec [512]byte
			copy(splSec[:], "eGON.BT0-SENTINEL-SPL")
			copy(blSec[:], "EPFW-SENTINEL-BOOTLOADER")
			disk.sectors[16] = splSec
			disk.sectors[20480] = blSec

			if err := ApplySDExpandPlan(disk, plan, 1024*1024); err != nil {
				t.Fatalf("ApplySDExpandPlan(%s) failed: %v", tc.name, err)
			}
			if disk.touchedBoot {
				t.Fatalf("ApplySDExpandPlan(%s) illegally wrote to boot region LBA 1..24575", tc.name)
			}
			if disk.sectors[16] != splSec || disk.sectors[20480] != blSec {
				t.Fatalf("boot region sentinel sectors corrupted")
			}

			// Verify VBR + backup VBR (+6)
			vbr := disk.sectors[epassSDFatStartSector]
			vbrBak := disk.sectors[epassSDFatStartSector+6]
			if vbr != vbrBak {
				t.Fatalf("primary and backup VBR differ")
			}
			if vbr[13] != tc.wantSPC ||
				binary.LittleEndian.Uint32(vbr[28:32]) != epassSDFatStartSector ||
				binary.LittleEndian.Uint32(vbr[32:36]) != wantPartSecs ||
				binary.LittleEndian.Uint32(vbr[36:40]) != plan.FATSectors ||
				binary.LittleEndian.Uint32(vbr[67:71]) != epassSDExpandSerial ||
				string(vbr[71:82]) != epassSDFatVolumeLabel ||
				string(vbr[82:90]) != "FAT32   " {
				t.Fatalf("VBR fields mismatch for %s", tc.name)
			}

			// Verify FSInfo + backup FSInfo (+7)
			fsi := disk.sectors[epassSDFatStartSector+1]
			fsiBak := disk.sectors[epassSDFatStartSector+7]
			if fsi != fsiBak ||
				binary.LittleEndian.Uint32(fsi[0:4]) != 0x41615252 ||
				binary.LittleEndian.Uint32(fsi[484:488]) != 0x61417272 ||
				binary.LittleEndian.Uint32(fsi[488:492]) != plan.Clusters-1 {
				t.Fatalf("FSInfo fields mismatch for %s", tc.name)
			}

			// Verify FAT1 & FAT2 head sectors
			fat1 := disk.sectors[epassSDFatStartSector+uint64(plan.ReservedSectors)]
			fat2 := disk.sectors[epassSDFatStartSector+uint64(plan.ReservedSectors)+uint64(plan.FATSectors)]
			if fat1 != fat2 ||
				binary.LittleEndian.Uint32(fat1[0:4]) != 0x0FFFFFF8 ||
				binary.LittleEndian.Uint32(fat1[4:8]) != 0x0FFFFFFF ||
				binary.LittleEndian.Uint32(fat1[8:12]) != 0x0FFFFFFF {
				t.Fatalf("FAT1/FAT2 head mismatch for %s", tc.name)
			}

			// Verify RootDir volume label sector
			root := disk.sectors[epassSDFatStartSector+uint64(plan.SysSectors)]
			if string(root[0:11]) != epassSDFatVolumeLabel || root[11] != 0x08 {
				t.Fatalf("RootDir label mismatch: %q attr=0x%02X", string(root[0:11]), root[11])
			}

			// Verify GPT backup tail wipe
			tailStart := disk.totalSectors - epassSDGPTBackupTailSectors
			var gptJunk [512]byte
			copy(gptJunk[:], "EFI PART")
			disk.sectors[disk.totalSectors-1] = gptJunk
			disk.sectors[tailStart] = gptJunk
			wiped, err := WipeGPTBackupTail(disk, diskBytes, 52*1024*1024)
			if err != nil || !wiped {
				t.Fatalf("WipeGPTBackupTail failed: wiped=%v err=%v", wiped, err)
			}
			if _, exists := disk.sectors[disk.totalSectors-1]; exists {
				t.Fatalf("last GPT backup sector was not zeroed")
			}
			if _, exists := disk.sectors[tailStart]; exists {
				t.Fatalf("first GPT backup sector was not zeroed")
			}
		})
	}
}

func TestSDExpandSkipsNonArkEPassImages(t *testing.T) {
	diskBytes := uint64(32) * 1024 * 1024 * 1024

	// 1. Wrong partition type (Linux ext4 0x83)
	m1 := makeArkEPassTestMBR(81920)
	m1[446+4] = 0x83
	if plan, ok, err := BuildSDExpandPlan(m1, diskBytes, 0); err != nil || ok || plan != nil {
		t.Fatalf("expected non-FAT32 MBR skipped, got plan=%v ok=%v err=%v", plan, ok, err)
	}

	// 2. Wrong start sector (standard 2048 instead of 24576)
	m2 := makeArkEPassTestMBR(81920)
	binary.LittleEndian.PutUint32(m2[446+8:446+12], 2048)
	if plan, ok, err := BuildSDExpandPlan(m2, diskBytes, 0); err != nil || ok || plan != nil {
		t.Fatalf("expected non-24576 start MBR skipped, got plan=%v ok=%v err=%v", plan, ok, err)
	}

	// 3. Non-empty partition 2
	m3 := makeArkEPassTestMBR(81920)
	m3[446+16+4] = 0x83
	if plan, ok, err := BuildSDExpandPlan(m3, diskBytes, 0); err != nil || ok || plan != nil {
		t.Fatalf("expected multi-partition MBR skipped, got plan=%v ok=%v err=%v", plan, ok, err)
	}

	// 4. Bad signature
	m4 := makeArkEPassTestMBR(81920)
	m4[510] = 0x00
	if plan, ok, err := BuildSDExpandPlan(m4, diskBytes, 0); err != nil || ok || plan != nil {
		t.Fatalf("expected invalid signature MBR skipped, got plan=%v ok=%v err=%v", plan, ok, err)
	}

	// 5. Disk too small (<= 24576 + 73728 sectors)
	m5 := makeArkEPassTestMBR(81920)
	if plan, ok, err := BuildSDExpandPlan(m5, 48*1024*1024, 0); err != nil || ok || plan != nil {
		t.Fatalf("expected small disk skipped, got plan=%v ok=%v err=%v", plan, ok, err)
	}
}
