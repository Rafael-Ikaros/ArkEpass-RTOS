package core

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
)

const (
	epassSDFatStartSector       = 24576
	epassSDMinExpandExtra       = 73728
	epassSDFatReservedSectors   = 32
	epassSDFatNumFats           = 2
	epassSDFatMinClusters       = 65525
	epassSDFatVolumeLabel       = "EPASS-SD   "
	epassSDExpandSerial         = 0x2026E003
	epassSDGPTBackupTailSectors = 33
	epassSDSectorSize           = 512
)

// SDExpandPlan holds the precomputed MBR/FAT32 metadata and zero-fill range
// needed to expand a freshly written ArkEPass hybrid SD image to full card size
// without modifying any boot sector in LBA 1..24575.
type SDExpandPlan struct {
	StartLBA          uint32
	PartSectors       uint32
	SectorsPerCluster uint8
	ReservedSectors   uint16
	NumFATs           uint8
	FATSectors        uint32
	SysSectors        uint32
	Clusters          uint32
	ZeroStartLBA      uint64
	ZeroSectors       uint64
	VolumeSerial      uint32

	MBR     [512]byte
	VBR     [512]byte
	FSInfo  [512]byte
	FATHead [512]byte
	RootDir [512]byte
}

// IsArkEPassHybridMBR verifies that origMBR is a valid ArkEPass hybrid cold-boot MBR:
// 0x55AA signature, Partition 1 type 0x0C (FAT32 LBA) starting at LBA 24576,
// and Partitions 2..4 completely empty.
func IsArkEPassHybridMBR(origMBR []byte) bool {
	if len(origMBR) < epassSDSectorSize {
		return false
	}
	if origMBR[510] != 0x55 || origMBR[511] != 0xAA {
		return false
	}
	if origMBR[446+4] != 0x0C {
		return false
	}
	if binary.LittleEndian.Uint32(origMBR[446+8:446+12]) != epassSDFatStartSector {
		return false
	}
	if origMBR[446+16+4] != 0 || origMBR[446+32+4] != 0 || origMBR[446+48+4] != 0 {
		return false
	}
	return true
}

// BuildSDExpandPlan computes the full-disk FAT32 expansion geometry and boot structures
// matching port/vfs_storage.c::sd_format_fat32_partition byte-for-byte.
// Returns (nil, false, nil) when origMBR is not an ArkEPass hybrid MBR or diskSizeBytes
// is too small to expand beyond the factory image.
func BuildSDExpandPlan(origMBR []byte, diskSizeBytes uint64, serial uint32) (*SDExpandPlan, bool, error) {
	if !IsArkEPassHybridMBR(origMBR) {
		return nil, false, nil
	}
	diskSectors := diskSizeBytes / epassSDSectorSize
	if diskSectors <= epassSDFatStartSector+epassSDMinExpandExtra {
		return nil, false, nil
	}

	target64 := diskSectors - epassSDFatStartSector
	if target64 > 0xFFFFFFFF {
		target64 = 0xFFFFFFFF
	}
	partSectors := uint32(target64)
	if serial == 0 {
		serial = epassSDExpandSerial
	}

	var spc uint8
	switch {
	case partSectors < 532480: // < 260 MiB
		spc = 1
	case partSectors < 16777216: // < 8 GiB
		spc = 8
	case partSectors < 33554432: // < 16 GiB
		spc = 16
	case partSectors < 67108864: // < 32 GiB
		spc = 32
	default: // >= 32 GiB (64/128/256 GB SDXC)
		spc = 64
	}

	const reserved uint16 = epassSDFatReservedSectors
	const numFats uint8 = epassSDFatNumFats

	var fatSecs, sysect, clusters uint32
	for it := 0; it < 4; it++ {
		sysect = uint32(reserved) + uint32(numFats)*fatSecs
		if partSectors <= sysect {
			return nil, false, errors.New("FAT32 partition too small for system area")
		}
		clusters = (partSectors - sysect) / uint32(spc)
		fatSecs = uint32(((uint64(clusters)+2)*4 + 511) / 512)
	}
	sysect = uint32(reserved) + uint32(numFats)*fatSecs
	if partSectors <= sysect {
		return nil, false, errors.New("FAT32 partition too small after geometry convergence")
	}
	clusters = (partSectors - sysect) / uint32(spc)
	if clusters < epassSDFatMinClusters {
		return nil, false, fmt.Errorf("FAT32 cluster count %d below minimum %d", clusters, epassSDFatMinClusters)
	}

	plan := &SDExpandPlan{
		StartLBA:          epassSDFatStartSector,
		PartSectors:       partSectors,
		SectorsPerCluster: spc,
		ReservedSectors:   reserved,
		NumFATs:           numFats,
		FATSectors:        fatSecs,
		SysSectors:        sysect,
		Clusters:          clusters,
		ZeroStartLBA:      uint64(epassSDFatStartSector) + uint64(reserved),
		ZeroSectors:       uint64(numFats)*uint64(fatSecs) + uint64(spc),
		VolumeSerial:      serial,
	}

	// 1. Updated MBR (strictly modifies Partition 1 sector count at offset 446+12 only)
	copy(plan.MBR[:], origMBR[:epassSDSectorSize])
	binary.LittleEndian.PutUint32(plan.MBR[446+12:446+16], partSectors)

	// 2. FAT32 VBR (written to StartLBA and backup StartLBA+6)
	vbr := &plan.VBR
	vbr[0], vbr[1], vbr[2] = 0xEB, 0x58, 0x90
	copy(vbr[3:11], "MSDOS5.0")
	binary.LittleEndian.PutUint16(vbr[11:13], epassSDSectorSize)
	vbr[13] = spc
	binary.LittleEndian.PutUint16(vbr[14:16], reserved)
	vbr[16] = numFats
	binary.LittleEndian.PutUint16(vbr[17:19], 0)
	binary.LittleEndian.PutUint16(vbr[19:21], 0)
	vbr[21] = 0xF8
	binary.LittleEndian.PutUint16(vbr[22:24], 0)
	binary.LittleEndian.PutUint16(vbr[24:26], 63)
	binary.LittleEndian.PutUint16(vbr[26:28], 255)
	binary.LittleEndian.PutUint32(vbr[28:32], epassSDFatStartSector)
	binary.LittleEndian.PutUint32(vbr[32:36], partSectors)
	binary.LittleEndian.PutUint32(vbr[36:40], fatSecs)
	binary.LittleEndian.PutUint16(vbr[40:42], 0)
	binary.LittleEndian.PutUint16(vbr[42:44], 0)
	binary.LittleEndian.PutUint32(vbr[44:48], 2) // Root cluster = 2
	binary.LittleEndian.PutUint16(vbr[48:50], 1) // FSInfo sector = 1
	binary.LittleEndian.PutUint16(vbr[50:52], 6) // Backup VBR sector = 6
	vbr[64] = 0x80
	vbr[66] = 0x29
	binary.LittleEndian.PutUint32(vbr[67:71], serial)
	copy(vbr[71:82], epassSDFatVolumeLabel)
	copy(vbr[82:90], "FAT32   ")
	vbr[510], vbr[511] = 0x55, 0xAA

	// 3. FSInfo (written to StartLBA+1 and backup StartLBA+7)
	fsi := &plan.FSInfo
	binary.LittleEndian.PutUint32(fsi[0:4], 0x41615252)
	binary.LittleEndian.PutUint32(fsi[484:488], 0x61417272)
	binary.LittleEndian.PutUint32(fsi[488:492], clusters-1)
	binary.LittleEndian.PutUint32(fsi[492:496], 3)
	fsi[510], fsi[511] = 0x55, 0xAA

	// 4. FAT1 & FAT2 head sector (clusters 0, 1, and root cluster 2 EOF)
	fat := &plan.FATHead
	binary.LittleEndian.PutUint32(fat[0:4], 0x0FFFFFF8)
	binary.LittleEndian.PutUint32(fat[4:8], 0x0FFFFFFF)
	binary.LittleEndian.PutUint32(fat[8:12], 0x0FFFFFFF)

	// 5. Root directory cluster 2 volume label entry
	root := &plan.RootDir
	copy(root[0:11], epassSDFatVolumeLabel)
	root[11] = 0x08

	return plan, true, nil
}

// ApplySDExpandPlan writes the zero-filled FAT1/FAT2/RootCluster2 area and all
// updated MBR/VBR/FSInfo/FATHead/RootDir sectors to a sector-aligned WriteSeeker.
// LBA 1..24575 (SPL, RTOS, Bootloader) is never written.
func ApplySDExpandPlan(w io.WriteSeeker, plan *SDExpandPlan, chunkSize int) error {
	if w == nil || plan == nil {
		return errors.New("invalid expand writer or plan")
	}
	if chunkSize < epassSDSectorSize {
		chunkSize = 1024 * 1024
	}
	chunkSize = (chunkSize / epassSDSectorSize) * epassSDSectorSize
	chunkSectors := uint64(chunkSize / epassSDSectorSize)

	writeAtLBA := func(lba uint64, data []byte) error {
		off := int64(lba * epassSDSectorSize)
		if _, err := w.Seek(off, io.SeekStart); err != nil {
			return fmt.Errorf("seek LBA %d: %w", lba, err)
		}
		n, err := w.Write(data)
		if err != nil || n != len(data) {
			return fmt.Errorf("write LBA %d (%d B): %w", lba, len(data), err)
		}
		return nil
	}

	// 1. Zero-fill FAT1 + FAT2 + Root Cluster 2 in large aligned chunks
	zeroBuf := make([]byte, chunkSize)
	cur := plan.ZeroStartLBA
	rem := plan.ZeroSectors
	for rem > 0 {
		n := rem
		if n > chunkSectors {
			n = chunkSectors
		}
		if err := writeAtLBA(cur, zeroBuf[:int(n*epassSDSectorSize)]); err != nil {
			return err
		}
		cur += n
		rem -= n
	}

	// 2. Write VBR & backup VBR (+6)
	start := uint64(plan.StartLBA)
	if err := writeAtLBA(start, plan.VBR[:]); err != nil {
		return err
	}
	if err := writeAtLBA(start+6, plan.VBR[:]); err != nil {
		return err
	}

	// 3. Write FSInfo & backup FSInfo (+7)
	if err := writeAtLBA(start+1, plan.FSInfo[:]); err != nil {
		return err
	}
	if err := writeAtLBA(start+7, plan.FSInfo[:]); err != nil {
		return err
	}

	// 4. Write FAT1 & FAT2 head sectors
	fat1LBA := start + uint64(plan.ReservedSectors)
	fat2LBA := fat1LBA + uint64(plan.FATSectors)
	if err := writeAtLBA(fat1LBA, plan.FATHead[:]); err != nil {
		return err
	}
	if err := writeAtLBA(fat2LBA, plan.FATHead[:]); err != nil {
		return err
	}

	// 5. Write Root Directory cluster 2 label sector
	if err := writeAtLBA(start+uint64(plan.SysSectors), plan.RootDir[:]); err != nil {
		return err
	}

	// 6. Commit updated MBR at LBA 0 last (only Partition 1 sector count modified)
	if err := writeAtLBA(0, plan.MBR[:]); err != nil {
		return err
	}
	return nil
}

// WipeGPTBackupTail zeroes the last 33 sectors (16.5 KiB) of diskSizeBytes to remove
// any residual GPT backup header/entries when diskSizeBytes > writtenBytes + 33*512.
func WipeGPTBackupTail(w io.WriteSeeker, diskSizeBytes, writtenBytes uint64) (bool, error) {
	tailBytes := uint64(epassSDGPTBackupTailSectors * epassSDSectorSize)
	if diskSizeBytes <= writtenBytes+tailBytes {
		return false, nil
	}
	totalSectors := diskSizeBytes / epassSDSectorSize
	if totalSectors <= epassSDGPTBackupTailSectors {
		return false, nil
	}
	startOff := int64((totalSectors - epassSDGPTBackupTailSectors) * epassSDSectorSize)
	if _, err := w.Seek(startOff, io.SeekStart); err != nil {
		return false, fmt.Errorf("seek GPT backup tail: %w", err)
	}
	zeros := make([]byte, tailBytes)
	n, err := w.Write(zeros)
	if err != nil || uint64(n) != tailBytes {
		return false, fmt.Errorf("wipe GPT backup tail: %w", err)
	}
	return true, nil
}
