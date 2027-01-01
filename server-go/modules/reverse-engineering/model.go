package reverseengineering

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"sort"
	"strings"
)

// inspectModelArtifact inspects GGUF, safetensors, PyTorch ZIP, and raw Python
// pickle files statically without ever executing or unpickling untrusted code.
func inspectModelArtifact(op string, art *loadedArtifact) (*Evidence, *ErrorDetail) {
	det := detectArtifactFormats(art.Bytes, art.Path)
	switch det.PrimaryFormat {
	case "gguf":
		return inspectGGUF(op, art)
	case "safetensors":
		return inspectSafetensors(op, art)
	case "python-pickle":
		return inspectPickleStatic(op, art, art.Bytes, "python-pickle")
	case "pytorch-zip", "zip":
		zr, err := zip.NewReader(bytes.NewReader(art.Bytes), art.Size)
		if err != nil {
			return nil, targetMalformedError(op, "pytorch-zip", fmt.Sprintf("invalid PyTorch zip archive: %v", err), "Verify the model archive.", nil)
		}
		for _, f := range zr.File {
			if strings.HasSuffix(f.Name, ".pkl") || strings.HasSuffix(f.Name, "/data.pkl") || f.Name == "data.pkl" {
				rc, err := f.Open()
				if err != nil {
					return nil, targetMalformedError(op, "pytorch-zip", fmt.Sprintf("cannot open %q: %v", f.Name, err), "Verify the archive.", nil)
				}
				raw, _ := io.ReadAll(io.LimitReader(rc, 4*1024*1024))
				_ = rc.Close()
				ev, ed := inspectPickleStatic(op, art, raw, "pytorch-zip")
				if ev != nil {
					ev.Observed["pickle_member"] = f.Name
				}
				return ev, ed
			}
		}
		return nil, targetUnsupportedError(op, "zip archive contains no pickle member (.pkl)",
			"Use re.archive to inspect this ZIP container.", map[string]any{"detected_format": det.PrimaryFormat})
	default:
		return nil, targetUnsupportedError(
			op,
			fmt.Sprintf("model artifact inspection supports GGUF, safetensors, and PyTorch/pickle (detected %q)", det.PrimaryFormat),
			fmt.Sprintf("Run re.inspect or %v instead.", det.NextProbes),
			map[string]any{"detected_format": det.PrimaryFormat},
		)
	}
}

func inspectGGUF(op string, art *loadedArtifact) (*Evidence, *ErrorDetail) {
	b := art.Bytes
	if len(b) < 24 || !bytes.Equal(b[:4], []byte("GGUF")) {
		return nil, targetMalformedError(op, "gguf", "GGUF header truncated (< 24 bytes)", "Verify the GGUF file.", nil)
	}
	version := binary.LittleEndian.Uint32(b[4:8])
	tensorCount := binary.LittleEndian.Uint64(b[8:16])
	kvCount := binary.LittleEndian.Uint64(b[16:24])
	if version < 2 || version > 3 {
		return nil, targetUnsupportedError(op, fmt.Sprintf("unsupported GGUF version %d (supported: 2, 3)", version),
			"Verify the file is a GGUF v2 or v3 model.", map[string]any{"version": version})
	}

	pos := 24
	readU32 := func() (uint32, bool) {
		if pos+4 > len(b) {
			return 0, false
		}
		v := binary.LittleEndian.Uint32(b[pos : pos+4])
		pos += 4
		return v, true
	}
	readU64 := func() (uint64, bool) {
		if pos+8 > len(b) {
			return 0, false
		}
		v := binary.LittleEndian.Uint64(b[pos : pos+8])
		pos += 8
		return v, true
	}
	readStr := func() (string, bool) {
		n, ok := readU64()
		if !ok || n > 1024*1024 || uint64(pos)+n > uint64(len(b)) {
			return "", false
		}
		s := string(b[pos : pos+int(n)])
		pos += int(n)
		return s, true
	}

	var readVal func(vtype uint32, depth int) (any, bool)
	readVal = func(vtype uint32, depth int) (any, bool) {
		if depth > 4 {
			return nil, false
		}
		switch vtype {
		case 0: // UINT8
			if pos+1 > len(b) {
				return nil, false
			}
			v := b[pos]
			pos++
			return uint64(v), true
		case 1: // INT8
			if pos+1 > len(b) {
				return nil, false
			}
			v := int8(b[pos])
			pos++
			return int64(v), true
		case 2: // UINT16
			if pos+2 > len(b) {
				return nil, false
			}
			v := binary.LittleEndian.Uint16(b[pos : pos+2])
			pos += 2
			return uint64(v), true
		case 3: // INT16
			if pos+2 > len(b) {
				return nil, false
			}
			v := int16(binary.LittleEndian.Uint16(b[pos : pos+2]))
			pos += 2
			return int64(v), true
		case 4: // UINT32
			v, ok := readU32()
			return uint64(v), ok
		case 5: // INT32
			v, ok := readU32()
			return int64(int32(v)), ok
		case 6: // FLOAT32
			v, ok := readU32()
			return float64(math.Float32frombits(v)), ok
		case 7: // BOOL
			if pos+1 > len(b) {
				return nil, false
			}
			v := b[pos] != 0
			pos++
			return v, true
		case 8: // STRING
			return readStr()
		case 9: // ARRAY
			elemType, ok := readU32()
			if !ok {
				return nil, false
			}
			count, ok := readU64()
			if !ok || count > 1_000_000 {
				return nil, false
			}
			var preview []any
			for i := uint64(0); i < count; i++ {
				elem, ok := readVal(elemType, depth+1)
				if !ok {
					return nil, false
				}
				if i < 8 {
					preview = append(preview, elem)
				}
			}
			return map[string]any{"count": count, "preview": preview}, true
		case 10: // UINT64
			return readU64()
		case 11: // INT64
			v, ok := readU64()
			return int64(v), ok
		case 12: // FLOAT64
			v, ok := readU64()
			return math.Float64frombits(v), ok
		default:
			return nil, false
		}
	}

	kv := make(map[string]any)
	cov := CoverageComplete
	var limitations []string
	maxKV := uint64(512)
	for i := uint64(0); i < kvCount; i++ {
		if i >= maxKV {
			cov = CoveragePartial
			limitations = append(limitations, fmt.Sprintf("stopped reading GGUF KV entries after %d of %d", maxKV, kvCount))
			break
		}
		key, ok := readStr()
		if !ok {
			cov = CoveragePartial
			limitations = append(limitations, fmt.Sprintf("truncated GGUF KV key at entry %d", i))
			break
		}
		vtype, ok := readU32()
		if !ok {
			cov = CoveragePartial
			break
		}
		val, ok := readVal(vtype, 0)
		if !ok {
			cov = CoveragePartial
			limitations = append(limitations, fmt.Sprintf("unsupported or truncated GGUF KV value for %q", key))
			break
		}
		kv[key] = val
	}

	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "gguf"},
		Coverage:       cov,
		Summary: map[string]any{
			"format":       "gguf",
			"version":      version,
			"tensor_count": tensorCount,
			"kv_count":     kvCount,
			"architecture": kv["general.architecture"],
			"model_name":   kv["general.name"],
		},
		Observed: map[string]any{
			"version":      version,
			"tensor_count": tensorCount,
			"kv_count":     kvCount,
			"metadata":     kv,
		},
		Limitations: limitations,
	}, nil
}

func inspectSafetensors(op string, art *loadedArtifact) (*Evidence, *ErrorDetail) {
	if len(art.Bytes) < 10 {
		return nil, targetMalformedError(op, "safetensors", "safetensors header truncated", "Verify the file.", nil)
	}
	headerLen := binary.LittleEndian.Uint64(art.Bytes[:8])
	if headerLen == 0 || headerLen > 64*1024*1024 || uint64(len(art.Bytes)) < 8+headerLen {
		return nil, targetMalformedError(op, "safetensors", "declared safetensors header length is invalid or truncated", "Verify the file.", nil)
	}
	var parsed map[string]any
	if err := json.Unmarshal(art.Bytes[8:8+headerLen], &parsed); err != nil {
		return nil, targetMalformedError(op, "safetensors", fmt.Sprintf("invalid safetensors JSON header: %v", err), "Verify the file.", nil)
	}
	var meta any
	var tensors []map[string]any
	keys := make([]string, 0, len(parsed))
	for k := range parsed {
		if k == "__metadata__" {
			meta = parsed[k]
			continue
		}
		keys = append(keys, k)
	}
	sort.Strings(keys)
	for i, k := range keys {
		if i >= 1024 {
			break
		}
		if info, ok := parsed[k].(map[string]any); ok {
			tensors = append(tensors, map[string]any{
				"name":         k,
				"dtype":        info["dtype"],
				"shape":        info["shape"],
				"data_offsets": info["data_offsets"],
			})
		}
	}
	cov := CoverageComplete
	var limitations []string
	if len(keys) > len(tensors) {
		cov = CoveragePartial
		limitations = append(limitations, fmt.Sprintf("listed first %d of %d tensors", len(tensors), len(keys)))
	}
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: "safetensors"},
		Coverage:       cov,
		Summary: map[string]any{
			"format":       "safetensors",
			"header_bytes": headerLen,
			"tensor_count": len(keys),
		},
		Observed: map[string]any{
			"header_bytes": headerLen,
			"metadata":     meta,
			"tensor_count": len(keys),
			"tensors":      tensors,
		},
		Limitations: limitations,
	}, nil
}

// inspectPickleStatic walks Python pickle bytecode statically without ever
// deserializing or executing any object.
func inspectPickleStatic(op string, art *loadedArtifact, data []byte, format string) (*Evidence, *ErrorDetail) {
	const maxOpcodes = 100_000
	var globals []string
	var strStack []string
	var unsafeOps []string
	protocol := -1
	opCount := 0
	pos := 0
	cov := CoverageComplete
	var limitations []string

	readLine := func() (string, bool) {
		idx := bytes.IndexByte(data[pos:], '\n')
		if idx < 0 {
			return "", false
		}
		s := string(data[pos : pos+idx])
		pos += idx + 1
		return strings.TrimRight(s, "\r"), true
	}

	for pos < len(data) {
		if opCount >= maxOpcodes {
			cov = CoveragePartial
			limitations = append(limitations, fmt.Sprintf("stopped pickle opcode walk at %d opcodes", maxOpcodes))
			break
		}
		opcode := data[pos]
		pos++
		opCount++

		switch opcode {
		case '.': // STOP
			pos = len(data)
		case 0x80: // PROTO
			if pos >= len(data) {
				cov = CoveragePartial
				break
			}
			protocol = int(data[pos])
			pos++
		case 0x95: // FRAME (8-byte length)
			if pos+8 > len(data) {
				cov = CoveragePartial
				break
			}
			pos += 8
		case 'c': // GLOBAL: module\nname\n
			mod, ok1 := readLine()
			sym, ok2 := readLine()
			if !ok1 || !ok2 {
				cov = CoveragePartial
				break
			}
			globals = append(globals, mod+"."+sym)
		case 0x93: // STACK_GLOBAL
			if len(strStack) >= 2 {
				sym := strStack[len(strStack)-1]
				mod := strStack[len(strStack)-2]
				strStack = strStack[:len(strStack)-2]
				globals = append(globals, mod+"."+sym)
			} else {
				globals = append(globals, "<dynamic STACK_GLOBAL>")
			}
		case 0x8c: // SHORT_BINUNICODE
			if pos >= len(data) {
				cov = CoveragePartial
				break
			}
			n := int(data[pos])
			pos++
			if pos+n > len(data) {
				cov = CoveragePartial
				break
			}
			strStack = append(strStack, string(data[pos:pos+n]))
			if len(strStack) > 64 {
				strStack = strStack[len(strStack)-64:]
			}
			pos += n
		case 'X', 'T': // BINUNICODE / BINSTRING (4-byte len)
			if pos+4 > len(data) {
				cov = CoveragePartial
				break
			}
			n := int(binary.LittleEndian.Uint32(data[pos : pos+4]))
			pos += 4
			if n < 0 || pos+n > len(data) {
				cov = CoveragePartial
				break
			}
			strStack = append(strStack, string(data[pos:pos+n]))
			if len(strStack) > 64 {
				strStack = strStack[len(strStack)-64:]
			}
			pos += n
		case 'R': // REDUCE
			unsafeOps = append(unsafeOps, "REDUCE")
		case 'b': // BUILD
			unsafeOps = append(unsafeOps, "BUILD")
		case 'i': // INST
			unsafeOps = append(unsafeOps, "INST")
			_, _ = readLine()
			_, _ = readLine()
		case 'o': // OBJ
			unsafeOps = append(unsafeOps, "OBJ")
		case 0x81: // NEWOBJ
			unsafeOps = append(unsafeOps, "NEWOBJ")
		case 0x92: // NEWOBJ_EX
			unsafeOps = append(unsafeOps, "NEWOBJ_EX")
		case 'K', 'h', 'q': // 1-byte arg (BININT1, BINGET, BINPUT)
			pos++
		case 'M': // BININT2
			pos += 2
		case 'J', 'j', 'r': // 4-byte arg (BININT, LONG_BINGET, LONG_BINPUT)
			pos += 4
		case 'G': // BINFLOAT
			pos += 8
		case 'U': // SHORT_BINSTRING
			if pos >= len(data) {
				break
			}
			n := int(data[pos])
			pos += 1 + n
		case 'C': // SHORT_BINBYTES
			if pos >= len(data) {
				break
			}
			n := int(data[pos])
			pos += 1 + n
		case 'B': // BINBYTES
			if pos+4 > len(data) {
				break
			}
			n := int(binary.LittleEndian.Uint32(data[pos : pos+4]))
			pos += 4 + n
		case 0x8a: // LONG1
			if pos >= len(data) {
				break
			}
			n := int(data[pos])
			pos += 1 + n
		case 0x8b: // LONG4
			if pos+4 > len(data) {
				break
			}
			n := int(binary.LittleEndian.Uint32(data[pos : pos+4]))
			pos += 4 + n
		case 'S', 'I', 'F', 'L', 'V', 'g', 'p': // newline-terminated text opcodes
			if _, ok := readLine(); !ok {
				cov = CoveragePartial
				pos = len(data)
			}
		}
	}

	sort.Strings(globals)
	return &Evidence{
		Operation:      op,
		ProvenanceTier: "tier3_untrusted",
		Target:         TargetIdentity{Path: art.Path, SizeBytes: art.Size, SHA256: art.SHA256, Format: format},
		Coverage:       cov,
		Summary: map[string]any{
			"format":            format,
			"pickle_protocol":   protocol,
			"opcodes_walked":    opCount,
			"global_count":      len(globals),
			"unsafe_op_count":   len(unsafeOps),
			"executed_unpickle": false,
		},
		Observed: map[string]any{
			"pickle_protocol":   protocol,
			"opcodes_walked":    opCount,
			"globals":           globals,
			"unsafe_opcodes":    unsafeOps,
			"executed_unpickle": false,
		},
		Limitations: limitations,
	}, nil
}
