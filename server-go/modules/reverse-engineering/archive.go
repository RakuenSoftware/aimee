package reverseengineering

import (
	"archive/tar"
	"archive/zip"
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"sort"
	"strconv"
)

type archiveEntry struct {
	Path             string `json:"path"`
	Kind             string `json:"kind"` // "file" | "dir" | "symlink" | "other"
	Size             int64  `json:"size"`
	CompressedSize   int64  `json:"compressed_size,omitempty"`
	SHA256           string `json:"sha256,omitempty"`
	Offset           int64  `json:"offset,omitempty"`
	Unpacked         bool   `json:"unpacked,omitempty"`
	PreviewUTF8      string `json:"preview_utf8,omitempty"`
	PreviewTruncated bool   `json:"preview_truncated,omitempty"`
}

func (m *Module) inspectArchive(op string, art *loadedArtifact, memberFilter string, offset, limit int, maxEntriesOpt, maxInflateOpt, maxRatioOpt *int64) (*Evidence, *ErrorDetail) {
	maxEntries, entriesSrc, entriesSpec, errDetail := m.settings.ResolveInt64(op, "max_archive_entries", SettingMaxArchiveEntries, maxEntriesOpt)
	if errDetail != nil {
		return nil, errDetail
	}
	maxInflate, inflateSrc, inflateSpec, errDetail := m.settings.ResolveInt64(op, "max_inflate_bytes", SettingMaxInflateBytes, maxInflateOpt)
	if errDetail != nil {
		return nil, errDetail
	}
	maxRatio, ratioSrc, ratioSpec, errDetail := m.settings.ResolveInt64(op, "max_inflate_ratio", SettingMaxInflateRatio, maxRatioOpt)
	if errDetail != nil {
		return nil, errDetail
	}

	det := detectArtifactFormats(art.Bytes, art.Path)
	switch det.PrimaryFormat {
	case "zip", "apk", "jar", "vsix", "pytorch-zip":
		return inspectZipArchive(op, art, det.PrimaryFormat, memberFilter, offset, limit,
			maxEntries, entriesSrc, entriesSpec,
			maxInflate, inflateSrc, inflateSpec,
			maxRatio, ratioSrc, ratioSpec)
	case "asar":
		return inspectASARArchive(op, art, memberFilter, offset, limit, maxEntries, entriesSrc, entriesSpec)
	case "tar", "tar-gzip", "gzip":
		return inspectTarArchive(op, art, det.PrimaryFormat, memberFilter, offset, limit,
			maxEntries, entriesSrc, entriesSpec,
			maxInflate, inflateSrc, inflateSpec,
			maxRatio, ratioSrc, ratioSpec)
	default:
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("target format %q is not a supported archive (zip/jar/apk/vsix/asar/tar/tar.gz)", det.PrimaryFormat),
			fmt.Sprintf("Run re.inspect or one of %v instead.", det.NextProbes),
			map[string]any{"detected_format": det.PrimaryFormat, "leading_hex": art.LeadingHex},
		)
	}
}

func inspectZipArchive(
	op string,
	art *loadedArtifact,
	format string,
	memberFilter string,
	offset, limit int,
	maxEntries int64, entriesSrc string, entriesSpec SettingSpec,
	maxInflate int64, inflateSrc string, inflateSpec SettingSpec,
	maxRatio int64, ratioSrc string, ratioSpec SettingSpec,
) (*Evidence, *ErrorDetail) {
	zr, err := zip.NewReader(bytes.NewReader(art.Bytes), art.Size)
	if err != nil {
		return nil, targetMalformedError(op, format, fmt.Sprintf("invalid ZIP archive: %v", err),
			"Verify the archive is complete and not truncated.",
			map[string]any{"leading_hex": art.LeadingHex, "size_bytes": art.Size})
	}
	if int64(len(zr.File)) > maxEntries {
		return nil, adjustableBudgetError(
			op,
			fmt.Sprintf("archive declares %d entries, exceeding max_archive_entries (%d)", len(zr.File), maxEntries),
			fmt.Sprintf("Retry with max_archive_entries >= %d or update max_archive_entries via re.settings.", len(zr.File)),
			LimitDetail{
				ControlKind:   "setting",
				Setting:       string(SettingMaxArchiveEntries),
				Parameter:     "max_archive_entries",
				Unit:          entriesSpec.Unit,
				Effective:     maxEntries,
				Default:       entriesSpec.Default,
				Minimum:       entriesSpec.Minimum,
				Maximum:       entriesSpec.Maximum,
				RequiredValue: int64Ptr(int64(len(zr.File))),
				Source:        entriesSrc,
			},
		)
	}

	var entries []archiveEntry
	var totalInflated int64
	var memberMatched bool
	for _, f := range zr.File {
		kind := "file"
		if f.FileInfo().IsDir() {
			kind = "dir"
		}
		e := archiveEntry{
			Path:           f.Name,
			Kind:           kind,
			Size:           int64(f.UncompressedSize64),
			CompressedSize: int64(f.CompressedSize64),
		}
		if kind == "file" && f.CompressedSize64 > 0 {
			ratio := int64(f.UncompressedSize64 / f.CompressedSize64)
			if ratio > maxRatio {
				return nil, adjustableBudgetError(
					op,
					fmt.Sprintf("archive member %q has compression ratio %dx exceeding max_inflate_ratio (%dx)", f.Name, ratio, maxRatio),
					"Inspect with a higher max_inflate_ratio only if this archive is trusted and legitimately highly compressible.",
					LimitDetail{
						ControlKind:   "setting",
						Setting:       string(SettingMaxInflateRatio),
						Parameter:     "max_inflate_ratio",
						Unit:          ratioSpec.Unit,
						Effective:     maxRatio,
						Default:       ratioSpec.Default,
						Minimum:       ratioSpec.Minimum,
						Maximum:       ratioSpec.Maximum,
						RequiredValue: int64Ptr(ratio),
						Source:        ratioSrc,
					},
				)
			}
		}

		wantRead := memberFilter != "" && f.Name == memberFilter
		if wantRead && kind == "file" {
			memberMatched = true
			rc, err := f.Open()
			if err != nil {
				return nil, targetMalformedError(op, format, fmt.Sprintf("cannot decompress member %q: %v", f.Name, err),
					"Verify archive member integrity.", map[string]any{"member": f.Name})
			}
			remaining := maxInflate - totalInflated
			if remaining < 0 {
				remaining = 0
			}
			raw, readErr := io.ReadAll(io.LimitReader(rc, remaining+1))
			_ = rc.Close()
			if readErr != nil {
				return nil, targetMalformedError(op, format, fmt.Sprintf("failed reading member %q: %v", f.Name, readErr),
					"Verify archive member integrity.", map[string]any{"member": f.Name})
			}
			if int64(len(raw)) > remaining {
				return nil, adjustableBudgetError(
					op,
					fmt.Sprintf("inflating member %q exceeds max_inflate_bytes (%d bytes)", f.Name, maxInflate),
					"Raise max_inflate_bytes via parameter or re.settings and retry.",
					LimitDetail{
						ControlKind: "setting",
						Setting:     string(SettingMaxInflateBytes),
						Parameter:   "max_inflate_bytes",
						Unit:        inflateSpec.Unit,
						Effective:   maxInflate,
						Default:     inflateSpec.Default,
						Minimum:     inflateSpec.Minimum,
						Maximum:     inflateSpec.Maximum,
						Source:      inflateSrc,
					},
				)
			}
			if f.CompressedSize64 > 0 && int64(len(raw))/int64(f.CompressedSize64) > maxRatio {
				actualRatio := int64(len(raw)) / int64(f.CompressedSize64)
				return nil, adjustableBudgetError(
					op,
					fmt.Sprintf("member %q actual inflation ratio %dx exceeds max_inflate_ratio (%dx)", f.Name, actualRatio, maxRatio),
					"Raise max_inflate_ratio only if this archive is trusted.",
					LimitDetail{
						ControlKind:   "setting",
						Setting:       string(SettingMaxInflateRatio),
						Parameter:     "max_inflate_ratio",
						Unit:          ratioSpec.Unit,
						Effective:     maxRatio,
						Default:       ratioSpec.Default,
						Minimum:       ratioSpec.Minimum,
						Maximum:       ratioSpec.Maximum,
						RequiredValue: int64Ptr(actualRatio),
						Source:        ratioSrc,
					},
				)
			}
			totalInflated += int64(len(raw))
			sum := sha256.Sum256(raw)
			e.SHA256 = hex.EncodeToString(sum[:])
			const previewMax = 4096
			if len(raw) > previewMax {
				e.PreviewUTF8 = string(raw[:previewMax])
				e.PreviewTruncated = true
			} else {
				e.PreviewUTF8 = string(raw)
			}
		}
		if memberFilter == "" || wantRead {
			entries = append(entries, e)
		}
	}

	if memberFilter != "" && !memberMatched {
		return nil, lookupMissError(
			op,
			"member_not_found",
			fmt.Sprintf("archive member %q not found in %q", memberFilter, art.Path),
			"List archive members without member filter to see exact stored paths.",
			nil,
		)
	}

	page, truncated := paginateSlice(entries, offset, limit)
	cov := CoverageComplete
	if truncated {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: format},
		Coverage:       cov,
		Summary: map[string]any{
			"format":      format,
			"entry_count": len(entries),
			"returned":    len(page),
			"truncated":   truncated,
		},
		Observed: map[string]any{
			"entries":   page,
			"total":     len(entries),
			"offset":    offset,
			"limit":     limit,
			"truncated": truncated,
		},
	}, nil
}

// inspectASARArchive parses an Electron ASAR pickle-framed JSON header safely.
func inspectASARArchive(op string, art *loadedArtifact, memberFilter string, offset, limit int, maxEntries int64, entriesSrc string, entriesSpec SettingSpec) (*Evidence, *ErrorDetail) {
	if len(art.Bytes) < 16 {
		return nil, targetMalformedError(op, "asar", "ASAR header truncated (< 16 bytes)", "Obtain a complete ASAR archive.", nil)
	}
	headerSize := binary.LittleEndian.Uint32(art.Bytes[4:8])
	jsonSize := binary.LittleEndian.Uint32(art.Bytes[12:16])
	dataOffset := uint64(8) + uint64(headerSize)
	if uint64(16+jsonSize) > uint64(len(art.Bytes)) || dataOffset > uint64(len(art.Bytes)) {
		return nil, targetMalformedError(op, "asar", "ASAR declared header extends past end of file", "Obtain a complete ASAR archive.", nil)
	}
	var root map[string]any
	if err := json.Unmarshal(art.Bytes[16:16+jsonSize], &root); err != nil {
		return nil, targetMalformedError(op, "asar", fmt.Sprintf("malformed ASAR JSON header: %v", err), "Verify the ASAR archive.", nil)
	}

	var entries []archiveEntry
	var exceeded bool
	var walk func(prefix string, node map[string]any)
	walk = func(prefix string, node map[string]any) {
		if exceeded {
			return
		}
		files, ok := node["files"].(map[string]any)
		if !ok {
			return
		}
		names := make([]string, 0, len(files))
		for name := range files {
			names = append(names, name)
		}
		sort.Strings(names)
		for _, name := range names {
			if int64(len(entries)) >= maxEntries {
				exceeded = true
				return
			}
			full := name
			if prefix != "" {
				full = prefix + "/" + name
			}
			child, ok := files[name].(map[string]any)
			if !ok {
				continue
			}
			if _, isDir := child["files"]; isDir {
				entries = append(entries, archiveEntry{Path: full, Kind: "dir"})
				walk(full, child)
				continue
			}
			var size int64
			if sz, ok := child["size"].(float64); ok {
				size = int64(sz)
			}
			var off int64
			if s, ok := child["offset"].(string); ok {
				off, _ = strconv.ParseInt(s, 10, 64)
			}
			unpacked, _ := child["unpacked"].(bool)
			e := archiveEntry{Path: full, Kind: "file", Size: size, Offset: off, Unpacked: unpacked}
			if memberFilter != "" && full == memberFilter && !unpacked && off >= 0 && size >= 0 {
				start := dataOffset + uint64(off)
				end := start + uint64(size)
				if end <= uint64(len(art.Bytes)) {
					raw := art.Bytes[start:end]
					sum := sha256.Sum256(raw)
					e.SHA256 = hex.EncodeToString(sum[:])
					const previewMax = 4096
					if len(raw) > previewMax {
						e.PreviewUTF8 = string(raw[:previewMax])
						e.PreviewTruncated = true
					} else {
						e.PreviewUTF8 = string(raw)
					}
				}
			}
			entries = append(entries, e)
		}
	}
	walk("", root)
	if exceeded {
		return nil, adjustableBudgetError(
			op,
			fmt.Sprintf("ASAR entry count exceeded max_archive_entries (%d)", maxEntries),
			"Raise max_archive_entries via parameter or re.settings and retry.",
			LimitDetail{
				ControlKind: "setting",
				Setting:     string(SettingMaxArchiveEntries),
				Parameter:   "max_archive_entries",
				Unit:        entriesSpec.Unit,
				Effective:   maxEntries,
				Default:     entriesSpec.Default,
				Minimum:     entriesSpec.Minimum,
				Maximum:     entriesSpec.Maximum,
				Source:      entriesSrc,
			},
		)
	}
	if memberFilter != "" {
		var matched []archiveEntry
		for _, e := range entries {
			if e.Path == memberFilter {
				matched = append(matched, e)
			}
		}
		if len(matched) == 0 {
			return nil, lookupMissError(op, "member_not_found", fmt.Sprintf("ASAR member %q not found", memberFilter),
				"Call re.archive without member filter to list stored ASAR paths.", nil)
		}
		entries = matched
	}
	page, truncated := paginateSlice(entries, offset, limit)
	cov := CoverageComplete
	if truncated {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "asar"},
		Coverage:       cov,
		Summary:        map[string]any{"format": "asar", "entry_count": len(entries), "returned": len(page), "truncated": truncated},
		Observed:       map[string]any{"entries": page, "total": len(entries), "offset": offset, "limit": limit, "truncated": truncated},
	}, nil
}

func inspectTarArchive(
	op string,
	art *loadedArtifact,
	format string,
	memberFilter string,
	offset, limit int,
	maxEntries int64, entriesSrc string, entriesSpec SettingSpec,
	maxInflate int64, inflateSrc string, inflateSpec SettingSpec,
	maxRatio int64, ratioSrc string, ratioSpec SettingSpec,
) (*Evidence, *ErrorDetail) {
	var stream io.Reader = bytes.NewReader(art.Bytes)
	if format == "gzip" || format == "tar-gzip" {
		gz, err := gzip.NewReader(bytes.NewReader(art.Bytes))
		if err != nil {
			return nil, targetMalformedError(op, format, fmt.Sprintf("invalid gzip stream: %v", err), "Verify the compressed archive.", nil)
		}
		defer gz.Close()
		raw, err := io.ReadAll(io.LimitReader(gz, maxInflate+1))
		if err != nil {
			return nil, targetMalformedError(op, format, fmt.Sprintf("failed decompressing gzip stream: %v", err), "Verify the compressed archive.", nil)
		}
		if int64(len(raw)) > maxInflate {
			return nil, adjustableBudgetError(
				op,
				fmt.Sprintf("decompressed stream exceeds max_inflate_bytes (%d bytes)", maxInflate),
				"Raise max_inflate_bytes via parameter or re.settings and retry.",
				LimitDetail{
					ControlKind: "setting",
					Setting:     string(SettingMaxInflateBytes),
					Parameter:   "max_inflate_bytes",
					Unit:        inflateSpec.Unit,
					Effective:   maxInflate,
					Default:     inflateSpec.Default,
					Minimum:     inflateSpec.Minimum,
					Maximum:     inflateSpec.Maximum,
					Source:      inflateSrc,
				},
			)
		}
		if art.Size > 0 && int64(len(raw))/art.Size > maxRatio {
			actualRatio := int64(len(raw)) / art.Size
			return nil, adjustableBudgetError(
				op,
				fmt.Sprintf("gzip inflation ratio %dx exceeds max_inflate_ratio (%dx)", actualRatio, maxRatio),
				"Raise max_inflate_ratio only if this archive is trusted.",
				LimitDetail{
					ControlKind:   "setting",
					Setting:       string(SettingMaxInflateRatio),
					Parameter:     "max_inflate_ratio",
					Unit:          ratioSpec.Unit,
					Effective:     maxRatio,
					Default:       ratioSpec.Default,
					Minimum:       ratioSpec.Minimum,
					Maximum:       ratioSpec.Maximum,
					RequiredValue: int64Ptr(actualRatio),
					Source:        ratioSrc,
				},
			)
		}
		stream = bytes.NewReader(raw)
	}

	tr := tar.NewReader(stream)
	var entries []archiveEntry
	matched := false
	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, targetMalformedError(op, format, fmt.Sprintf("malformed tar header: %v", err), "Verify the tar archive.", nil)
		}
		if int64(len(entries)) >= maxEntries {
			return nil, adjustableBudgetError(
				op,
				fmt.Sprintf("tar entry count exceeded max_archive_entries (%d)", maxEntries),
				"Raise max_archive_entries via parameter or re.settings and retry.",
				LimitDetail{
					ControlKind: "setting",
					Setting:     string(SettingMaxArchiveEntries),
					Parameter:   "max_archive_entries",
					Unit:        entriesSpec.Unit,
					Effective:   maxEntries,
					Default:     entriesSpec.Default,
					Minimum:     entriesSpec.Minimum,
					Maximum:     entriesSpec.Maximum,
					Source:      entriesSrc,
				},
			)
		}
		kind := "other"
		switch hdr.Typeflag {
		case tar.TypeReg, tar.TypeRegA:
			kind = "file"
		case tar.TypeDir:
			kind = "dir"
		case tar.TypeSymlink, tar.TypeLink:
			kind = "symlink"
		}
		e := archiveEntry{Path: hdr.Name, Kind: kind, Size: hdr.Size}
		if memberFilter != "" && hdr.Name == memberFilter {
			matched = true
			if kind == "file" {
				raw, _ := io.ReadAll(io.LimitReader(tr, 64*1024))
				sum := sha256.Sum256(raw)
				e.SHA256 = hex.EncodeToString(sum[:])
				if len(raw) > 4096 {
					e.PreviewUTF8 = string(raw[:4096])
					e.PreviewTruncated = true
				} else {
					e.PreviewUTF8 = string(raw)
				}
			}
			entries = append(entries, e)
		} else if memberFilter == "" {
			entries = append(entries, e)
		}
	}
	if memberFilter != "" && !matched {
		return nil, lookupMissError(op, "member_not_found", fmt.Sprintf("tar member %q not found", memberFilter),
			"Call re.archive without member filter to list stored tar entries.", nil)
	}
	page, truncated := paginateSlice(entries, offset, limit)
	cov := CoverageComplete
	if truncated {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: format},
		Coverage:       cov,
		Summary:        map[string]any{"format": format, "entry_count": len(entries), "returned": len(page), "truncated": truncated},
		Observed:       map[string]any{"entries": page, "total": len(entries), "offset": offset, "limit": limit, "truncated": truncated},
	}, nil
}
