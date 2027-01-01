package reverseengineering

import (
	"bytes"
	"debug/buildinfo"
	"debug/dwarf"
	"debug/elf"
	"debug/macho"
	"debug/pe"
	"encoding/binary"
	"fmt"
	"io"
	"regexp"
	"sort"
	"strings"
)

// TriBool preserves explicit epistemic uncertainty instead of coalescing
// unobserved properties to false.
type TriBool string

const (
	TriTrue    TriBool = "true"
	TriFalse   TriBool = "false"
	TriUnknown TriBool = "unknown"
)

type binarySection struct {
	Name   string `json:"name"`
	Type   string `json:"type,omitempty"`
	Flags  string `json:"flags,omitempty"`
	Addr   uint64 `json:"addr"`
	Offset uint64 `json:"offset"`
	Size   uint64 `json:"size"`
}

type binarySymbol struct {
	Name    string `json:"name"`
	Section string `json:"section,omitempty"`
	Value   uint64 `json:"value"`
	Size    uint64 `json:"size,omitempty"`
	Library string `json:"library,omitempty"`
}

func paginateSlice[T any](items []T, offset, limit int) ([]T, bool) {
	if offset < 0 {
		offset = 0
	}
	if limit <= 0 {
		limit = 200
	}
	if offset >= len(items) {
		return []T{}, false
	}
	end := offset + limit
	truncated := false
	if end < len(items) {
		truncated = true
	} else {
		end = len(items)
	}
	return items[offset:end], truncated
}

func inspectBinary(op string, art *loadedArtifact, offset, limit int, maxEntries int64) (*Evidence, *ErrorDetail) {
	det := detectArtifactFormats(art.Bytes, art.Path)
	r := bytes.NewReader(art.Bytes)

	switch det.PrimaryFormat {
	case "elf":
		return inspectELFBinary(op, art, r, offset, limit, maxEntries)
	case "pe":
		return inspectPEBinary(op, art, r, offset, limit, maxEntries)
	case "macho":
		return inspectMachOBinary(op, art, r, offset, limit, maxEntries)
	case "macho-fat":
		return inspectMachOFatBinary(op, art, r)
	default:
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("target format %q is not an ELF, PE, or Mach-O executable", det.PrimaryFormat),
			fmt.Sprintf("Run one of the detected probes (%s) instead of %s.", strings.Join(det.NextProbes, ", "), op),
			map[string]any{"detected_format": det.PrimaryFormat, "leading_hex": art.LeadingHex, "size_bytes": art.Size},
		)
	}
}

func inspectELFBinary(op string, art *loadedArtifact, r *bytes.Reader, offset, limit int, maxEntries int64) (*Evidence, *ErrorDetail) {
	f, err := elf.NewFile(r)
	if err != nil {
		return nil, targetMalformedError(op, "elf", fmt.Sprintf("invalid ELF image: %v", err),
			"Verify the file is a complete, uncorrupted ELF binary.",
			map[string]any{"leading_hex": art.LeadingHex, "size_bytes": art.Size})
	}
	defer f.Close()

	sections := make([]binarySection, 0, len(f.Sections))
	for _, s := range f.Sections {
		if int64(len(sections)) >= maxEntries {
			break
		}
		sections = append(sections, binarySection{
			Name:   s.Name,
			Type:   s.Type.String(),
			Flags:  s.Flags.String(),
			Addr:   s.Addr,
			Offset: s.Offset,
			Size:   s.Size,
		})
	}

	var interpreter string
	segments := make([]map[string]any, 0, len(f.Progs))
	for _, p := range f.Progs {
		segments = append(segments, map[string]any{
			"type":   p.Type.String(),
			"flags":  p.Flags.String(),
			"vaddr":  p.Vaddr,
			"offset": p.Off,
			"filesz": p.Filesz,
			"memsz":  p.Memsz,
		})
		if p.Type == elf.PT_INTERP && p.Filesz > 0 && p.Filesz <= 4096 {
			if raw, err := io.ReadAll(io.LimitReader(p.Open(), 4096)); err == nil {
				interpreter = strings.TrimRight(string(raw), "\x00")
			}
		}
	}

	libs, _ := f.ImportedLibraries()
	sort.Strings(libs)

	var rpaths []string
	if vals, err := f.DynString(elf.DT_RUNPATH); err == nil {
		rpaths = append(rpaths, vals...)
	}
	if vals, err := f.DynString(elf.DT_RPATH); err == nil {
		rpaths = append(rpaths, vals...)
	}

	var allSyms []binarySymbol
	var limitations []string
	syms, symErr := f.Symbols()
	if symErr == nil {
		for _, sym := range syms {
			if sym.Name == "" {
				continue
			}
			sec := ""
			if int(sym.Section) >= 0 && int(sym.Section) < len(f.Sections) {
				sec = f.Sections[sym.Section].Name
			}
			allSyms = append(allSyms, binarySymbol{Name: sym.Name, Section: sec, Value: sym.Value, Size: sym.Size})
		}
	} else {
		limitations = append(limitations, "static symbol table (.symtab) absent or unreadable")
	}
	if len(allSyms) == 0 {
		if dsyms, derr := f.DynamicSymbols(); derr == nil {
			for _, sym := range dsyms {
				if sym.Name == "" {
					continue
				}
				allSyms = append(allSyms, binarySymbol{Name: sym.Name, Value: sym.Value, Size: sym.Size})
			}
		}
	}
	sort.Slice(allSyms, func(i, j int) bool {
		if allSyms[i].Value != allSyms[j].Value {
			return allSyms[i].Value < allSyms[j].Value
		}
		return allSyms[i].Name < allSyms[j].Name
	})

	dwarfUnits := collectDWARFUnits(f.DWARF)
	pageSyms, symsTruncated := paginateSlice(allSyms, offset, limit)
	coverage := CoverageComplete
	if symsTruncated || int64(len(f.Sections)) > maxEntries {
		coverage = CoveragePartial
	}

	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "elf"},
		Coverage:       coverage,
		Summary: map[string]any{
			"format":           "elf",
			"class":            f.Class.String(),
			"machine":          f.Machine.String(),
			"type":             f.Type.String(),
			"entry":            fmt.Sprintf("0x%x", f.Entry),
			"interpreter":      interpreter,
			"section_count":    len(f.Sections),
			"segment_count":    len(f.Progs),
			"library_count":    len(libs),
			"symbol_count":     len(allSyms),
			"dwarf_unit_count": len(dwarfUnits),
		},
		Observed: map[string]any{
			"class":             f.Class.String(),
			"byte_order":        f.Data.String(),
			"osabi":             f.OSABI.String(),
			"machine":           f.Machine.String(),
			"type":              f.Type.String(),
			"entry_vaddr":       f.Entry,
			"address_space":     "virtual_address",
			"interpreter":       interpreter,
			"rpaths":            rpaths,
			"libraries":         libs,
			"sections":          sections,
			"segments":          segments,
			"symbols":           pageSyms,
			"symbols_total":     len(allSyms),
			"symbols_truncated": symsTruncated,
			"dwarf_units":       dwarfUnits,
		},
		Limitations: limitations,
	}, nil
}

func inspectPEBinary(op string, art *loadedArtifact, r *bytes.Reader, offset, limit int, maxEntries int64) (*Evidence, *ErrorDetail) {
	f, err := pe.NewFile(r)
	if err != nil {
		return nil, targetMalformedError(op, "pe", fmt.Sprintf("invalid PE image: %v", err),
			"Verify the file is a valid Windows PE executable or DLL.",
			map[string]any{"leading_hex": art.LeadingHex, "size_bytes": art.Size})
	}
	defer f.Close()

	sections := make([]binarySection, 0, len(f.Sections))
	for _, s := range f.Sections {
		if int64(len(sections)) >= maxEntries {
			break
		}
		sections = append(sections, binarySection{
			Name:   s.Name,
			Flags:  fmt.Sprintf("0x%x", s.Characteristics),
			Addr:   uint64(s.VirtualAddress),
			Offset: uint64(s.Offset),
			Size:   uint64(s.Size),
		})
	}

	libs, _ := f.ImportedLibraries()
	sort.Strings(libs)
	allSyms := make([]binarySymbol, 0, len(f.Symbols))
	for _, sym := range f.Symbols {
		if sym.Name == "" {
			continue
		}
		allSyms = append(allSyms, binarySymbol{Name: sym.Name, Value: uint64(sym.Value)})
	}
	pageSyms, truncated := paginateSlice(allSyms, offset, limit)
	var entryRVA uint64
	var imageBase uint64
	switch oh := f.OptionalHeader.(type) {
	case *pe.OptionalHeader32:
		entryRVA = uint64(oh.AddressOfEntryPoint)
		imageBase = uint64(oh.ImageBase)
	case *pe.OptionalHeader64:
		entryRVA = uint64(oh.AddressOfEntryPoint)
		imageBase = oh.ImageBase
	}
	dwarfUnits := collectDWARFUnits(f.DWARF)
	cov := CoverageComplete
	if truncated {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "pe"},
		Coverage:       cov,
		Summary: map[string]any{
			"format":        "pe",
			"machine":       fmt.Sprintf("0x%x", f.Machine),
			"entry_rva":     fmt.Sprintf("0x%x", entryRVA),
			"image_base":    fmt.Sprintf("0x%x", imageBase),
			"section_count": len(f.Sections),
			"library_count": len(libs),
			"symbol_count":  len(allSyms),
		},
		Observed: map[string]any{
			"machine":           f.Machine,
			"characteristics":   f.Characteristics,
			"entry_rva":         entryRVA,
			"image_base":        imageBase,
			"address_space":     "rva",
			"libraries":         libs,
			"sections":          sections,
			"symbols":           pageSyms,
			"symbols_total":     len(allSyms),
			"symbols_truncated": truncated,
			"dwarf_units":       dwarfUnits,
		},
	}, nil
}

func inspectMachOBinary(op string, art *loadedArtifact, r *bytes.Reader, offset, limit int, maxEntries int64) (*Evidence, *ErrorDetail) {
	f, err := macho.NewFile(r)
	if err != nil {
		return nil, targetMalformedError(op, "macho", fmt.Sprintf("invalid Mach-O image: %v", err),
			"Verify the file is a valid Mach-O binary.",
			map[string]any{"leading_hex": art.LeadingHex, "size_bytes": art.Size})
	}
	defer f.Close()

	sections := make([]binarySection, 0, len(f.Sections))
	for _, s := range f.Sections {
		if int64(len(sections)) >= maxEntries {
			break
		}
		sections = append(sections, binarySection{
			Name:   s.Seg + "." + s.Name,
			Flags:  fmt.Sprintf("0x%x", s.Flags),
			Addr:   s.Addr,
			Offset: uint64(s.Offset),
			Size:   s.Size,
		})
	}
	libs, _ := f.ImportedLibraries()
	sort.Strings(libs)
	var allSyms []binarySymbol
	if f.Symtab != nil {
		for _, sym := range f.Symtab.Syms {
			if sym.Name == "" {
				continue
			}
			allSyms = append(allSyms, binarySymbol{Name: sym.Name, Value: sym.Value})
		}
	}
	pageSyms, truncated := paginateSlice(allSyms, offset, limit)
	dwarfUnits := collectDWARFUnits(f.DWARF)
	cov := CoverageComplete
	if truncated {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "macho"},
		Coverage:       cov,
		Summary: map[string]any{
			"format":        "macho",
			"cpu":           f.Cpu.String(),
			"type":          f.Type.String(),
			"section_count": len(f.Sections),
			"library_count": len(libs),
			"symbol_count":  len(allSyms),
		},
		Observed: map[string]any{
			"cpu":               f.Cpu.String(),
			"type":              f.Type.String(),
			"flags":             f.Flags,
			"address_space":     "virtual_address",
			"libraries":         libs,
			"sections":          sections,
			"symbols":           pageSyms,
			"symbols_total":     len(allSyms),
			"symbols_truncated": truncated,
			"dwarf_units":       dwarfUnits,
		},
	}, nil
}

func inspectMachOFatBinary(op string, art *loadedArtifact, r *bytes.Reader) (*Evidence, *ErrorDetail) {
	ff, err := macho.NewFatFile(r)
	if err != nil {
		return nil, targetMalformedError(op, "macho-fat", fmt.Sprintf("invalid Mach-O universal binary: %v", err),
			"Verify the file is a valid Mach-O fat archive.",
			map[string]any{"leading_hex": art.LeadingHex, "size_bytes": art.Size})
	}
	defer ff.Close()

	slices := make([]map[string]any, 0, len(ff.Arches))
	for _, a := range ff.Arches {
		slices = append(slices, map[string]any{
			"cpu":    a.Cpu.String(),
			"offset": a.Offset,
			"size":   a.Size,
		})
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "macho-fat"},
		Coverage:       CoverageComplete,
		Summary: map[string]any{
			"format":      "macho-fat",
			"slice_count": len(slices),
		},
		Observed: map[string]any{
			"slices": slices,
		},
	}, nil
}

func collectDWARFUnits(loader func() (*dwarf.Data, error)) []string {
	d, err := loader()
	if err != nil || d == nil {
		return nil
	}
	reader := d.Reader()
	var units []string
	for len(units) < 256 {
		entry, err := reader.Next()
		if err != nil || entry == nil {
			break
		}
		if entry.Tag == dwarf.TagCompileUnit {
			if name, ok := entry.Val(dwarf.AttrName).(string); ok && name != "" {
				units = append(units, name)
			}
			reader.SkipChildren()
		}
	}
	return units
}

// inspectHardening computes security mitigations with explicit TriBool values so
// unobserved properties stay "unknown" rather than reading as absent.
func inspectHardening(op string, art *loadedArtifact) (*Evidence, *ErrorDetail) {
	det := detectArtifactFormats(art.Bytes, art.Path)
	r := bytes.NewReader(art.Bytes)
	switch det.PrimaryFormat {
	case "elf":
		f, err := elf.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "elf", fmt.Sprintf("invalid ELF image: %v", err),
				"Verify the ELF file is complete.", map[string]any{"leading_hex": art.LeadingHex})
		}
		defer f.Close()

		pie := TriFalse
		if f.Type == elf.ET_DYN {
			pie = TriTrue
		}
		nx := TriUnknown
		hasRelro := false
		for _, p := range f.Progs {
			if p.Type == elf.PT_GNU_STACK {
				if p.Flags&elf.PF_X == 0 {
					nx = TriTrue
				} else {
					nx = TriFalse
				}
			}
			if p.Type == elf.PT_GNU_RELRO {
				hasRelro = true
			}
		}
		relro := "none"
		if hasRelro {
			relro = "partial"
			if dynSec := f.SectionByType(elf.SHT_DYNAMIC); dynSec != nil {
				if flags, err := f.DynValue(elf.DT_FLAGS); err == nil {
					for _, fl := range flags {
						if fl&uint64(elf.DF_BIND_NOW) != 0 {
							relro = "full"
						}
					}
				}
				if flags1, err := f.DynValue(elf.DT_FLAGS_1); err == nil {
					for _, fl := range flags1 {
						if fl&uint64(elf.DF_1_NOW) != 0 {
							relro = "full"
						}
					}
				}
				if _, err := f.DynValue(elf.DT_BIND_NOW); err == nil {
					relro = "full"
				}
			}
		}

		canary := TriUnknown
		fortify := TriUnknown
		var checkSyms []elf.Symbol
		if ds, err := f.DynamicSymbols(); err == nil {
			checkSyms = append(checkSyms, ds...)
		}
		if ss, err := f.Symbols(); err == nil {
			checkSyms = append(checkSyms, ss...)
		}
		if len(checkSyms) > 0 {
			canary = TriFalse
			fortify = TriFalse
			for _, sym := range checkSyms {
				if sym.Name == "__stack_chk_fail" || sym.Name == "__stack_chk_guard" {
					canary = TriTrue
				}
				if strings.HasSuffix(sym.Name, "_chk") && strings.HasPrefix(sym.Name, "__") {
					fortify = TriTrue
				}
			}
		}
		stripped := TriTrue
		if f.Section(".symtab") != nil {
			stripped = TriFalse
		}

		posture := map[string]any{
			"pie":      pie,
			"nx":       nx,
			"relro":    relro,
			"canary":   canary,
			"fortify":  fortify,
			"stripped": stripped,
		}
		return &Evidence{
			Operation:      op,
			ProvenanceTier: "tier3_untrusted",
			Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "elf"},
			Coverage:       CoverageComplete,
			Summary:        posture,
			Observed:       posture,
		}, nil

	case "pe":
		f, err := pe.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "pe", fmt.Sprintf("invalid PE image: %v", err),
				"Verify the PE file is complete.", map[string]any{"leading_hex": art.LeadingHex})
		}
		defer f.Close()
		var dllChars uint16
		haveOpt := false
		switch oh := f.OptionalHeader.(type) {
		case *pe.OptionalHeader32:
			dllChars = oh.DllCharacteristics
			haveOpt = true
		case *pe.OptionalHeader64:
			dllChars = oh.DllCharacteristics
			haveOpt = true
		}
		flagTri := func(bit uint16) TriBool {
			if !haveOpt {
				return TriUnknown
			}
			if dllChars&bit != 0 {
				return TriTrue
			}
			return TriFalse
		}
		posture := map[string]any{
			"aslr_dynamic_base": flagTri(pe.IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE),
			"nx_compat":         flagTri(pe.IMAGE_DLLCHARACTERISTICS_NX_COMPAT),
			"guard_cf":          flagTri(pe.IMAGE_DLLCHARACTERISTICS_GUARD_CF),
			"force_integrity":   flagTri(pe.IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY),
			"no_seh":            flagTri(pe.IMAGE_DLLCHARACTERISTICS_NO_SEH),
			"high_entropy_va":   flagTri(pe.IMAGE_DLLCHARACTERISTICS_HIGH_ENTROPY_VA),
		}
		return &Evidence{
			Operation:      op,
			ProvenanceTier: "tier3_untrusted",
			Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "pe"},
			Coverage:       CoverageComplete,
			Summary:        posture,
			Observed:       posture,
		}, nil

	case "macho":
		f, err := macho.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "macho", fmt.Sprintf("invalid Mach-O image: %v", err),
				"Verify the Mach-O file is complete.", map[string]any{"leading_hex": art.LeadingHex})
		}
		defer f.Close()
		pie := TriFalse
		if f.Flags&macho.FlagPIE != 0 {
			pie = TriTrue
		}
		allowStackExec := TriFalse
		if f.Flags&macho.FlagAllowStackExecution != 0 {
			allowStackExec = TriTrue
		}
		posture := map[string]any{
			"pie":                   pie,
			"allow_stack_execution": allowStackExec,
			"flags":                 fmt.Sprintf("0x%x", f.Flags),
		}
		return &Evidence{
			Operation:      op,
			ProvenanceTier: "tier3_untrusted",
			Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "macho"},
			Coverage:       CoverageComplete,
			Summary:        posture,
			Observed:       posture,
		}, nil

	default:
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("hardening inspection applies to ELF, PE, and Mach-O executables (detected %q)", det.PrimaryFormat),
			fmt.Sprintf("Use re.inspect or one of %v for this artifact.", det.NextProbes),
			map[string]any{"detected_format": det.PrimaryFormat},
		)
	}
}

func inspectImportsOrExports(op string, art *loadedArtifact, exports bool, offset, limit int) (*Evidence, *ErrorDetail) {
	det := detectArtifactFormats(art.Bytes, art.Path)
	r := bytes.NewReader(art.Bytes)
	var rows []binarySymbol
	var libs []string
	var limitations []string

	switch det.PrimaryFormat {
	case "elf":
		f, err := elf.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "elf", fmt.Sprintf("invalid ELF image: %v", err), "Verify the ELF binary.", nil)
		}
		defer f.Close()
		libs, _ = f.ImportedLibraries()
		if !exports {
			imps, err := f.ImportedSymbols()
			if err != nil {
				limitations = append(limitations, fmt.Sprintf("imported symbols unavailable: %v", err))
			} else {
				for _, im := range imps {
					rows = append(rows, binarySymbol{Name: im.Name, Library: im.Library})
				}
			}
		} else {
			dsyms, err := f.DynamicSymbols()
			if err != nil {
				limitations = append(limitations, fmt.Sprintf("dynamic symbol table unavailable: %v", err))
			} else {
				for _, s := range dsyms {
					if s.Name == "" || s.Section == elf.SHN_UNDEF {
						continue
					}
					if elf.ST_BIND(s.Info) == elf.STB_GLOBAL || elf.ST_BIND(s.Info) == elf.STB_WEAK {
						rows = append(rows, binarySymbol{Name: s.Name, Value: s.Value, Size: s.Size})
					}
				}
			}
		}
	case "pe":
		f, err := pe.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "pe", fmt.Sprintf("invalid PE image: %v", err), "Verify the PE binary.", nil)
		}
		defer f.Close()
		libs, _ = f.ImportedLibraries()
		if !exports {
			imps, err := f.ImportedSymbols()
			if err != nil {
				limitations = append(limitations, fmt.Sprintf("PE imports unavailable: %v", err))
			} else {
				for _, im := range imps {
					name, lib, _ := strings.Cut(im, ":")
					rows = append(rows, binarySymbol{Name: name, Library: lib})
				}
			}
		} else {
			limitations = append(limitations, "PE export directory parsing uses COFF symbols when present; full export table requires an external backend")
			for _, sym := range f.Symbols {
				if sym.Name != "" {
					rows = append(rows, binarySymbol{Name: sym.Name, Value: uint64(sym.Value)})
				}
			}
		}
	case "macho":
		f, err := macho.NewFile(r)
		if err != nil {
			return nil, targetMalformedError(op, "macho", fmt.Sprintf("invalid Mach-O image: %v", err), "Verify the Mach-O binary.", nil)
		}
		defer f.Close()
		libs, _ = f.ImportedLibraries()
		if !exports {
			imps, err := f.ImportedSymbols()
			if err != nil {
				limitations = append(limitations, fmt.Sprintf("Mach-O imports unavailable: %v", err))
			} else {
				for _, im := range imps {
					rows = append(rows, binarySymbol{Name: im})
				}
			}
		} else if f.Symtab != nil {
			for _, s := range f.Symtab.Syms {
				if s.Name != "" && s.Sect != 0 && s.Type&0x01 != 0 {
					rows = append(rows, binarySymbol{Name: s.Name, Value: s.Value})
				}
			}
		}
	default:
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("import/export inspection applies to ELF, PE, and Mach-O executables (detected %q)", det.PrimaryFormat),
			fmt.Sprintf("Use re.inspect or %v instead.", det.NextProbes),
			map[string]any{"detected_format": det.PrimaryFormat},
		)
	}

	sort.Slice(rows, func(i, j int) bool {
		if rows[i].Library != rows[j].Library {
			return rows[i].Library < rows[j].Library
		}
		return rows[i].Name < rows[j].Name
	})
	sort.Strings(libs)
	page, truncated := paginateSlice(rows, offset, limit)
	cov := CoverageComplete
	if truncated || len(limitations) > 0 {
		cov = CoveragePartial
	}
	field := "imports"
	if exports {
		field = "exports"
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: det.PrimaryFormat},
		Coverage:       cov,
		Summary: map[string]any{
			"format":        det.PrimaryFormat,
			"total":         len(rows),
			"returned":      len(page),
			"truncated":     truncated,
			"library_count": len(libs),
		},
		Observed: map[string]any{
			"libraries": libs,
			field:       page,
			"total":     len(rows),
			"offset":    offset,
			"limit":     limit,
			"truncated": truncated,
		},
		Limitations: limitations,
	}, nil
}

func inspectGoBinary(op string, art *loadedArtifact) (*Evidence, *ErrorDetail) {
	bi, err := buildinfo.Read(bytes.NewReader(art.Bytes))
	if err != nil {
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("no readable Go buildinfo embedded in %q: %v", art.Path, err),
			"Use re.binary or re.strings if this executable was not built with the Go toolchain.",
			map[string]any{"size_bytes": art.Size, "leading_hex": art.LeadingHex},
		)
	}
	deps := make([]map[string]any, 0, len(bi.Deps))
	for _, d := range bi.Deps {
		entry := map[string]any{"path": d.Path, "version": d.Version, "sum": d.Sum}
		if d.Replace != nil {
			entry["replace"] = map[string]any{"path": d.Replace.Path, "version": d.Replace.Version}
		}
		deps = append(deps, entry)
	}
	settings := make(map[string]string, len(bi.Settings))
	for _, s := range bi.Settings {
		settings[s.Key] = s.Value
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "go-binary"},
		Coverage:       CoverageComplete,
		Summary: map[string]any{
			"go_version":    bi.GoVersion,
			"main_path":     bi.Path,
			"main_module":   bi.Main.Path,
			"main_version":  bi.Main.Version,
			"dep_count":     len(deps),
			"setting_count": len(settings),
		},
		Observed: map[string]any{
			"go_version": bi.GoVersion,
			"path":       bi.Path,
			"main":       map[string]any{"path": bi.Main.Path, "version": bi.Main.Version, "sum": bi.Main.Sum},
			"deps":       deps,
			"settings":   settings,
		},
	}, nil
}

type extractedString struct {
	Offset   int64  `json:"offset"`
	Encoding string `json:"encoding"`
	Value    string `json:"value"`
}

func extractStrings(op string, art *loadedArtifact, minLen, offset, limit int, maxStrings int64, filterPattern string) (*Evidence, *ErrorDetail) {
	if minLen <= 0 {
		minLen = 4
	}
	var re *regexp.Regexp
	if filterPattern != "" {
		compiled, err := regexp.Compile(filterPattern)
		if err != nil {
			return nil, invalidRequestError(op, "pattern", fmt.Sprintf("invalid regular expression: %v", err),
				"Provide a valid RE2 regular expression in pattern.")
		}
		re = compiled
	}
	data := art.Bytes
	var found []extractedString
	hitCap := false

	// ASCII scan.
	start := -1
	for i := 0; i <= len(data); i++ {
		printable := i < len(data) && (data[i] >= 0x20 && data[i] <= 0x7e)
		if printable {
			if start < 0 {
				start = i
			}
			continue
		}
		if start >= 0 && i-start >= minLen {
			s := string(data[start:i])
			if re == nil || re.MatchString(s) {
				if int64(len(found)) >= maxStrings {
					hitCap = true
					break
				}
				found = append(found, extractedString{Offset: int64(start), Encoding: "ascii", Value: s})
			}
		}
		start = -1
	}

	// UTF-16LE scan (common in PE / .NET / Windows binaries).
	if !hitCap {
		var buf strings.Builder
		runStart := -1
		for i := 0; i+1 < len(data); i += 2 {
			u := binary.LittleEndian.Uint16(data[i : i+2])
			if u >= 0x20 && u <= 0x7e {
				if runStart < 0 {
					runStart = i
				}
				buf.WriteByte(byte(u))
				continue
			}
			if runStart >= 0 && buf.Len() >= minLen {
				s := buf.String()
				if re == nil || re.MatchString(s) {
					if int64(len(found)) >= maxStrings {
						hitCap = true
						break
					}
					found = append(found, extractedString{Offset: int64(runStart), Encoding: "utf16le", Value: s})
				}
			}
			buf.Reset()
			runStart = -1
		}
		if !hitCap && runStart >= 0 && buf.Len() >= minLen {
			s := buf.String()
			if re == nil || re.MatchString(s) {
				if int64(len(found)) < maxStrings {
					found = append(found, extractedString{Offset: int64(runStart), Encoding: "utf16le", Value: s})
				} else {
					hitCap = true
				}
			}
		}
	}

	page, pageTrunc := paginateSlice(found, offset, limit)
	cov := CoverageComplete
	var limitations []string
	if hitCap {
		cov = CoveragePartial
		limitations = append(limitations, fmt.Sprintf("stopped scanning after reaching max_strings=%d", maxStrings))
	} else if pageTrunc {
		cov = CoveragePartial
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: detectArtifactFormats(art.Bytes, art.Path).PrimaryFormat},
		Coverage:       cov,
		Summary: map[string]any{
			"total_collected": len(found),
			"returned":        len(page),
			"truncated":       hitCap || pageTrunc,
			"min_len":         minLen,
		},
		Observed: map[string]any{
			"address_space": "file_offset",
			"strings":       page,
			"total":         len(found),
			"offset":        offset,
			"limit":         limit,
			"truncated":     hitCap || pageTrunc,
		},
		Limitations: limitations,
	}, nil
}
