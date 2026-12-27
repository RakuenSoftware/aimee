package jsonx

import (
	"errors"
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
