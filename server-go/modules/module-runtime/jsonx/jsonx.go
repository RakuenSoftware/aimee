package jsonx

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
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
