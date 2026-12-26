package jsonx

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"strings"
)

// ErrTrailingData is returned when a JSON payload contains extra tokens after
// the first value.
var ErrTrailingData = errors.New("trailing data after JSON value")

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
