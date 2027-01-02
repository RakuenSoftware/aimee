package reverseengineering

import (
	"bytes"
	"compress/gzip"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"unicode/utf8"
)

type loadedArtifact struct {
	Path       string
	Size       int64
	SHA256     string
	Bytes      []byte
	LeadingHex string
}

// readBoundedArtifact validates a regular file (or optional inline base64
// artifact payload for remote thin clients, optionally gzip-compressed via
// content_encoding="gzip"), enforces the max_file_bytes admission limit with
// exact required_value reporting, and hashes the admitted bytes.
func (m *Module) readBoundedArtifact(op, rawPath, contentBase64, contentEncoding string, maxFileOverride *int64) (*loadedArtifact, *ErrorDetail) {
	limit, src, spec, errDetail := m.settings.ResolveInt64(op, "max_file_bytes", SettingMaxFileBytes, maxFileOverride)
	if errDetail != nil {
		return nil, errDetail
	}

	if strings.TrimSpace(contentBase64) != "" {
		enc := strings.ToLower(strings.TrimSpace(contentEncoding))
		if enc != "" && enc != "gzip" {
			return nil, invalidRequestError(
				op,
				"content_encoding",
				fmt.Sprintf("unsupported content_encoding %q", contentEncoding),
				"Omit content_encoding for raw base64 bytes, or pass content_encoding=\"gzip\" for gzip-compressed bytes.",
			)
		}
		estSize := int64(base64.StdEncoding.DecodedLen(len(contentBase64)))
		if estSize > spec.Maximum+3 {
			return nil, fixedCeilingError(
				op,
				fmt.Sprintf("inline artifact size (~%d bytes) exceeds the fixed maximum allowance of %d bytes", estSize, spec.Maximum),
				"Inspect a smaller artifact or extract the specific member of interest.",
				LimitDetail{
					Unit:          spec.Unit,
					Effective:     spec.Maximum,
					Default:       spec.Default,
					Minimum:       spec.Minimum,
					Maximum:       spec.Maximum,
					RequiredValue: int64Ptr(estSize),
				},
			)
		}
		data, err := base64.StdEncoding.DecodeString(strings.TrimSpace(contentBase64))
		if err != nil {
			return nil, invalidRequestError(
				op,
				"content_base64",
				fmt.Sprintf("invalid base64 payload: %v", err),
				"Pass standard base64-encoded artifact bytes in content_base64.",
			)
		}
		if enc == "gzip" {
			gzr, gerr := gzip.NewReader(bytes.NewReader(data))
			if gerr != nil {
				return nil, invalidRequestError(
					op,
					"content_base64",
					fmt.Sprintf("invalid gzip payload: %v", gerr),
					"Pass RFC 1952 gzip-compressed bytes when content_encoding=\"gzip\".",
				)
			}
			// Bound inflation to min(limit, spec.Maximum) + 1 so zip-bombs cannot exhaust memory.
			readCap := limit
			if readCap > spec.Maximum {
				readCap = spec.Maximum
			}
			inflated, rerr := io.ReadAll(io.LimitReader(gzr, readCap+1))
			cerr := gzr.Close()
			if rerr != nil {
				return nil, invalidRequestError(
					op,
					"content_base64",
					fmt.Sprintf("failed to decompress gzip payload: %v", rerr),
					"Pass a valid gzip stream when content_encoding=\"gzip\".",
				)
			}
			if int64(len(inflated)) > readCap {
				if readCap == spec.Maximum {
					return nil, fixedCeilingError(
						op,
						fmt.Sprintf("decompressed inline artifact exceeds the fixed maximum allowance of %d bytes", spec.Maximum),
						"Inspect a smaller artifact or extract the specific member of interest.",
						LimitDetail{
							Unit:          spec.Unit,
							Effective:     spec.Maximum,
							Default:       spec.Default,
							Minimum:       spec.Minimum,
							Maximum:       spec.Maximum,
							RequiredValue: int64Ptr(int64(len(inflated))),
						},
					)
				}
				ld := LimitDetail{
					ControlKind:   "setting",
					Setting:       string(SettingMaxFileBytes),
					Parameter:     "max_file_bytes",
					Unit:          spec.Unit,
					Effective:     limit,
					Default:       spec.Default,
					Minimum:       spec.Minimum,
					Maximum:       spec.Maximum,
					RequiredValue: int64Ptr(int64(len(inflated))),
					Source:        src,
				}
				if src == "request" {
					ld.ControlKind = "parameter"
				}
				return nil, adjustableBudgetError(
					op,
					fmt.Sprintf("decompressed inline artifact exceeds max_file_bytes (%d bytes)", limit),
					fmt.Sprintf("Retry with max_file_bytes > %d, or raise max_file_bytes via re.settings.", limit),
					ld,
				)
			}
			if cerr != nil {
				return nil, invalidRequestError(
					op,
					"content_base64",
					fmt.Sprintf("corrupt gzip trailer: %v", cerr),
					"Pass a valid gzip stream when content_encoding=\"gzip\".",
				)
			}
			data = inflated
		}
		size := int64(len(data))
		if size > spec.Maximum {
			return nil, fixedCeilingError(
				op,
				fmt.Sprintf("inline artifact size %d bytes exceeds the fixed maximum allowance of %d bytes", size, spec.Maximum),
				"Inspect a smaller artifact or extract the specific member of interest.",
				LimitDetail{
					Unit:          spec.Unit,
					Effective:     spec.Maximum,
					Default:       spec.Default,
					Minimum:       spec.Minimum,
					Maximum:       spec.Maximum,
					RequiredValue: int64Ptr(size),
				},
			)
		}
		if size > limit {
			ld := LimitDetail{
				ControlKind:   "setting",
				Setting:       string(SettingMaxFileBytes),
				Parameter:     "max_file_bytes",
				Unit:          spec.Unit,
				Effective:     limit,
				Default:       spec.Default,
				Minimum:       spec.Minimum,
				Maximum:       spec.Maximum,
				RequiredValue: int64Ptr(size),
				Source:        src,
			}
			if src == "request" {
				ld.ControlKind = "parameter"
			}
			return nil, adjustableBudgetError(
				op,
				fmt.Sprintf("inline artifact size %d bytes exceeds max_file_bytes (%d bytes)", size, limit),
				fmt.Sprintf("Retry with max_file_bytes >= %d, or raise max_file_bytes via re.settings.", size),
				ld,
			)
		}
		label := strings.TrimSpace(rawPath)
		if label == "" {
			label = "<inline>"
		}
		sum := sha256.Sum256(data)
		headLen := len(data)
		if headLen > 16 {
			headLen = 16
		}
		return &loadedArtifact{
			Path:       label,
			Size:       size,
			SHA256:     hex.EncodeToString(sum[:]),
			Bytes:      data,
			LeadingHex: hex.EncodeToString(data[:headLen]),
		}, nil
	}

	if strings.TrimSpace(rawPath) == "" {
		return nil, invalidRequestError(
			op,
			"path",
			"path (or content_base64) is required and must name a readable file",
			"Pass an absolute or workspace-relative file path in path, or inline bytes in content_base64.",
		)
	}
	clean := filepath.Clean(rawPath)
	info, err := os.Stat(clean)
	if err != nil {
		remediation := "Verify the file path exists and is readable by the server process, then retry."
		if errors.Is(err, os.ErrNotExist) {
			remediation = "Verify the file path exists on the aimee-server filesystem; if connected to a remote server, invoke via the thin client (`aimee re` or `aimee mcp-serve`, which auto-attaches local files up to 11 MiB raw or 64 MiB gzip-compressed) or place the artifact in a server-mounted workspace."
		}
		return nil, targetUnavailableError(
			op,
			fmt.Sprintf("cannot access target %q: %v", rawPath, err),
			remediation,
		)
	}
	if !info.Mode().IsRegular() {
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("target %q is not a regular file (mode=%s)", rawPath, info.Mode().String()),
			"Select a regular file artifact rather than a directory, socket, or device.",
			map[string]any{"mode": info.Mode().String()},
		)
	}

	size := info.Size()
	if size > spec.Maximum {
		return nil, fixedCeilingError(
			op,
			fmt.Sprintf("target size %d bytes exceeds the fixed maximum allowance of %d bytes", size, spec.Maximum),
			"Inspect a smaller artifact or extract the specific member of interest.",
			LimitDetail{
				Unit:          spec.Unit,
				Effective:     spec.Maximum,
				Default:       spec.Default,
				Minimum:       spec.Minimum,
				Maximum:       spec.Maximum,
				RequiredValue: int64Ptr(size),
			},
		)
	}
	if size > limit {
		ld := LimitDetail{
			ControlKind:   "setting",
			Setting:       string(SettingMaxFileBytes),
			Parameter:     "max_file_bytes",
			Unit:          spec.Unit,
			Effective:     limit,
			Default:       spec.Default,
			Minimum:       spec.Minimum,
			Maximum:       spec.Maximum,
			RequiredValue: int64Ptr(size),
			Source:        src,
		}
		if src == "request" {
			ld.ControlKind = "parameter"
		}
		return nil, adjustableBudgetError(
			op,
			fmt.Sprintf("target size %d bytes exceeds max_file_bytes (%d bytes)", size, limit),
			fmt.Sprintf("Retry with max_file_bytes >= %d, or raise max_file_bytes via re.settings.", size),
			ld,
		)
	}

	f, err := os.Open(clean)
	if err != nil {
		return nil, targetUnavailableError(
			op,
			fmt.Sprintf("cannot open target %q: %v", rawPath, err),
			"Verify file permissions and retry.",
		)
	}
	defer f.Close()

	// Read at most limit+1 so a file growing during read cannot silently overflow.
	data, err := io.ReadAll(io.LimitReader(f, limit+1))
	if err != nil {
		return nil, targetUnavailableError(
			op,
			fmt.Sprintf("failed reading target %q: %v", rawPath, err),
			"Verify storage health and retry.",
		)
	}
	if int64(len(data)) > limit {
		return nil, adjustableBudgetError(
			op,
			fmt.Sprintf("target grew past max_file_bytes (%d bytes) while reading", limit),
			"Wait for writes to finish or raise max_file_bytes and retry.",
			LimitDetail{
				ControlKind: "setting",
				Setting:     string(SettingMaxFileBytes),
				Parameter:   "max_file_bytes",
				Unit:        spec.Unit,
				Effective:   limit,
				Default:     spec.Default,
				Minimum:     spec.Minimum,
				Maximum:     spec.Maximum,
				Source:      src,
			},
		)
	}

	sum := sha256.Sum256(data)
	headLen := len(data)
	if headLen > 16 {
		headLen = 16
	}
	return &loadedArtifact{
		Path:       rawPath,
		Size:       int64(len(data)),
		SHA256:     hex.EncodeToString(sum[:]),
		Bytes:      data,
		LeadingHex: hex.EncodeToString(data[:headLen]),
	}, nil
}

type formatDetection struct {
	PrimaryFormat string
	Candidates    []string
	NextProbes    []string
	Notes         []string
}

func detectArtifactFormats(data []byte, path string) formatDetection {
	var cands []string
	var probes []string
	var notes []string
	addCand := func(f string) {
		for _, existing := range cands {
			if existing == f {
				return
			}
		}
		cands = append(cands, f)
	}
	addProbe := func(p string) {
		for _, existing := range probes {
			if existing == p {
				return
			}
		}
		probes = append(probes, p)
	}

	ext := strings.ToLower(filepath.Ext(path))

	switch {
	case len(data) >= 4 && bytes.Equal(data[:4], []byte{0x7f, 'E', 'L', 'F'}):
		addCand("elf")
		addProbe("re.binary")
		addProbe("re.hardening")
		addProbe("re.imports")
		addProbe("re.exports")
		addProbe("re.go_binary")
		addProbe("re.strings")
	case len(data) >= 2 && data[0] == 'M' && data[1] == 'Z':
		addCand("pe")
		addProbe("re.binary")
		addProbe("re.hardening")
		addProbe("re.imports")
		addProbe("re.exports")
		addProbe("re.go_binary")
		addProbe("re.strings")
	case isMachOMagic(data):
		addCand("macho")
		addProbe("re.binary")
		addProbe("re.hardening")
		addProbe("re.imports")
		addProbe("re.exports")
		addProbe("re.go_binary")
		addProbe("re.strings")
	case isMachOFatMagic(data):
		addCand("macho-fat")
		addProbe("re.binary")
		addProbe("re.hardening")
		addProbe("re.go_binary")
		addProbe("re.strings")
	case len(data) >= 4 && bytes.Equal(data[:4], []byte{0x00, 'a', 's', 'm'}):
		addCand("wasm")
		addProbe("re.strings")
	case len(data) >= 4 && bytes.Equal(data[:4], []byte("GGUF")):
		addCand("gguf")
		addProbe("re.model_artifact")
	case len(data) >= 4 && bytes.Equal(data[:4], []byte("PK\x03\x04")):
		switch ext {
		case ".apk":
			addCand("apk")
		case ".jar", ".war", ".ear":
			addCand("jar")
		case ".vsix":
			addCand("vsix")
		case ".pt", ".pth", ".ckpt":
			addCand("pytorch-zip")
			addProbe("re.model_artifact")
		default:
			addCand("zip")
		}
		addProbe("re.archive")
	case len(data) >= 2 && data[0] == 0x1f && data[1] == 0x8b:
		addCand("gzip")
		if strings.HasSuffix(strings.ToLower(path), ".tar.gz") || ext == ".tgz" {
			addCand("tar-gzip")
		}
		addProbe("re.archive")
	case len(data) >= 265 && bytes.Equal(data[257:262], []byte("ustar")):
		addCand("tar")
		addProbe("re.archive")
	case looksLikeASAR(data):
		addCand("asar")
		addProbe("re.archive")
	case len(data) >= 16 && bytes.Equal(data[:16], []byte("SQLite format 3\x00")):
		addCand("sqlite3")
		addProbe("re.strings")
	case len(data) >= 4 && bytes.Equal(data[:4], []byte{0xca, 0xfe, 0xba, 0xbe}):
		addCand("jvm-class")
		addProbe("re.strings")
	case len(data) >= 4 && bytes.Equal(data[:4], []byte("dex\n")):
		addCand("android-dex")
		addProbe("re.strings")
	case len(data) >= 5 && bytes.Equal(data[:5], []byte("%PDF-")):
		addCand("pdf")
		addProbe("re.strings")
	case looksLikeSafetensors(data, ext):
		addCand("safetensors")
		addProbe("re.model_artifact")
	case looksLikePickle(data, ext):
		addCand("python-pickle")
		addProbe("re.model_artifact")
	}

	if len(cands) == 0 && len(data) > 0 && utf8.Valid(data) {
		trimmed := bytes.TrimSpace(data)
		if len(trimmed) > 0 && (trimmed[0] == '{' || trimmed[0] == '[') && json.Valid(trimmed) {
			if ext == ".har" {
				addCand("har")
			} else {
				addCand("json")
			}
		} else if bytes.HasPrefix(data, []byte("#!")) {
			addCand("script")
		} else {
			addCand("utf8-text")
		}
		addProbe("re.strings")
	}

	if len(cands) == 0 {
		addCand("unrecognised")
		notes = append(notes, "File magic did not match a known container or executable header; leading bytes and digest are preserved.")
		addProbe("re.strings")
	}

	return formatDetection{
		PrimaryFormat: cands[0],
		Candidates:    cands,
		NextProbes:    probes,
		Notes:         notes,
	}
}

func isMachOMagic(data []byte) bool {
	if len(data) < 4 {
		return false
	}
	le := binary.LittleEndian.Uint32(data[:4])
	return le == 0xfeedface || le == 0xcefaedfe || le == 0xfeedfacf || le == 0xcffaedfe
}

func isMachOFatMagic(data []byte) bool {
	if len(data) < 8 {
		return false
	}
	be := binary.BigEndian.Uint32(data[:4])
	if be != 0xcafebabe && be != 0xcafebabf {
		return false
	}
	// Distinguish Mach-O Fat (small nfat_arch <= 32) from Java .class (version >= 45 in bytes 4..7).
	narch := binary.BigEndian.Uint32(data[4:8])
	return narch > 0 && narch <= 32
}

func looksLikeASAR(data []byte) bool {
	if len(data) < 16 {
		return false
	}
	if binary.LittleEndian.Uint32(data[0:4]) != 4 {
		return false
	}
	headerSize := binary.LittleEndian.Uint32(data[4:8])
	jsonSize := binary.LittleEndian.Uint32(data[12:16])
	if headerSize < 8 || jsonSize == 0 || uint64(16+jsonSize) > uint64(len(data)) {
		return false
	}
	return data[16] == '{'
}

func looksLikeSafetensors(data []byte, ext string) bool {
	if len(data) < 10 {
		return false
	}
	n := binary.LittleEndian.Uint64(data[:8])
	if n == 0 || n > 64*1024*1024 || uint64(len(data)) < 8+n {
		return false
	}
	if data[8] != '{' {
		return false
	}
	if ext == ".safetensors" {
		return true
	}
	return json.Valid(data[8 : 8+n])
}

func looksLikePickle(data []byte, ext string) bool {
	if len(data) >= 2 && data[0] == 0x80 && data[1] >= 2 && data[1] <= 5 {
		return true
	}
	return (ext == ".pkl" || ext == ".pickle") && len(data) > 0
}
