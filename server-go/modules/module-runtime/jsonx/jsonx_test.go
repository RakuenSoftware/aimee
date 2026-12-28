package jsonx

import (
	"errors"
	"math"
	"testing"
)

func TestDecodeStrict(t *testing.T) {
	type sample struct {
		Name string `json:"name"`
	}

	var got sample
	if err := DecodeStrict([]byte(`{"name":"aimee"}`), &got); err != nil {
		t.Fatalf("valid payload failed: %v", err)
	}
	if got.Name != "aimee" {
		t.Fatalf("got %q, want aimee", got.Name)
	}

	if err := DecodeStrict([]byte(`{"name":"aimee","extra":1}`), &got); err == nil {
		t.Fatal("expected error for unknown field")
	}
	if err := DecodeStrict([]byte(`{"name":"aimee"}{"name":"two"}`), &got); !errors.Is(err, ErrTrailingData) {
		t.Fatalf("trailing value err = %v, want ErrTrailingData", err)
	}
	if err := DecodeStrict([]byte(`{"name":"aimee"} garbage`), &got); err == nil {
		t.Fatal("expected error for trailing garbage")
	}
}

func TestFormatCJSONNumber(t *testing.T) {
	cases := []struct {
		in   float64
		want string
	}{
		{0, "0"},
		{3.0, "3"},
		{-42.0, "-42"},
		{0.30000000000000004, "0.3"},
		{math.NaN(), "null"},
		{math.Inf(1), "null"},
		{math.Inf(-1), "null"},
	}
	for _, tc := range cases {
		if got := FormatCJSONNumber(tc.in); got != tc.want {
			t.Errorf("FormatCJSONNumber(%v) = %q, want %q", tc.in, got, tc.want)
		}
	}
}
