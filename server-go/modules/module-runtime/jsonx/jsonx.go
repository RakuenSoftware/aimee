package jsonx

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"math"
	"strconv"
	"strings"
)

// ErrTrailingData is returned when a JSON payload contains extra tokens after
// the first value.
var ErrTrailingData = errors.New("trailing data after JSON value")

// ErrPayloadTooLarge is returned when a marshaled JSON value exceeds its bound.
var ErrPayloadTooLarge = errors.New("marshaled JSON exceeds maximum size")

// MarshalBounded marshals v as JSON and fails with ErrPayloadTooLarge when the
// encoded payload exceeds maxBytes.
func MarshalBounded(v any, maxBytes int) ([]byte, error) {
	encoded, err := json.Marshal(v)
	if err != nil {
		return nil, err
	}
	if maxBytes > 0 && len(encoded) > maxBytes {
		return nil, ErrPayloadTooLarge
	}
	return encoded, nil
}

// DecodeStrict decodes a single JSON value from data into dst, rejecting
// unknown struct fields and any trailing tokens.
func DecodeStrict(data []byte, dst any) error {
	return DecodeStrictReader(bytes.NewReader(data), dst)
}

// DecodeStrictReader decodes a single JSON value from r into dst, rejecting
// unknown struct fields and any trailing tokens.
func DecodeStrictReader(r io.Reader, dst any) error {
	dec := json.NewDecoder(r)
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return err
	}
	var trailing any
	if err := dec.Decode(&trailing); err != io.EOF {
		if err == nil {
			return ErrTrailingData
		}
		return err
	}
	return nil
}

// WriteCJSONString writes a JSON string literal using cJSON's escape set:
// ", \, and control characters < 0x20 are escaped, while /, <, >, &, and
// valid UTF-8 bytes are passed through verbatim.
func WriteCJSONString(b *strings.Builder, s string) {
	const hexDigits = "0123456789abcdef"
	b.WriteByte('"')
	start := 0
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 0x20 && c != '"' && c != '\\' {
			continue
		}
		if i > start {
			b.WriteString(s[start:i])
		}
		switch c {
		case '"':
			b.WriteString(`\"`)
		case '\\':
			b.WriteString(`\\`)
		case '\b':
			b.WriteString(`\b`)
		case '\f':
			b.WriteString(`\f`)
		case '\n':
			b.WriteString(`\n`)
		case '\r':
			b.WriteString(`\r`)
		case '\t':
			b.WriteString(`\t`)
		default:
			b.WriteString(`\u00`)
			b.WriteByte(hexDigits[c>>4])
			b.WriteByte(hexDigits[c&0xf])
		}
		start = i + 1
	}
	if start < len(s) {
		b.WriteString(s[start:])
	}
	b.WriteByte('"')
}

// ClampCJSONInt saturates d to the signed 32-bit integer bounds, matching
// cJSON's parse-time saturation of valueint.
func ClampCJSONInt(d float64) int32 {
	if d >= math.MaxInt32 {
		return math.MaxInt32
	}
	if d <= math.MinInt32 {
		return math.MinInt32
	}
	return int32(d)
}

func compareDouble(a, b float64) bool {
	maxVal := math.Abs(a)
	if math.Abs(b) > maxVal {
		maxVal = math.Abs(b)
	}
	const dblEpsilon = 2.220446049250313e-16
	return math.Abs(a-b) <= maxVal*dblEpsilon
}

// FormatCJSONNumber formats a float64 using cJSON's print_number rules:
// non-finite prints as "null"; values equal to their clamped int32 print as
// integers; otherwise 15 significant digits, widening to 17 only when 15 does
// not round-trip within DBL_EPSILON.
func FormatCJSONNumber(d float64) string {
	if math.IsNaN(d) || math.IsInf(d, 0) {
		return "null"
	}
	if vi := ClampCJSONInt(d); d == float64(vi) {
		return strconv.FormatInt(int64(vi), 10)
	}
	s := strconv.FormatFloat(d, 'g', 15, 64)
	if parsed, err := strconv.ParseFloat(s, 64); err != nil || !compareDouble(parsed, d) {
		s = strconv.FormatFloat(d, 'g', 17, 64)
	}
	return s
}
