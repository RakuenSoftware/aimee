package wire

import "testing"

func TestReaderWriterRoundTrip(t *testing.T) {
	w := NewWriter(64)
	w.U32(0x12345678)
	w.U16(0xabcd)
	w.U64(0x0102030405060708)
	w.I32(-42)
	w.BoolU32(true)
	w.BoolU32(false)
	w.Str("hello")
	w.Strings([]string{"a", "bb"})
	w.FixedStr("abcdef", 5)
	w.U8(0x7f)
	w.Bytes([]byte("raw"))
	w.FixedBytes([]byte("12345"), 4)

	r := NewReader(w.Buf, 0)
	if got := r.U32(); got != 0x12345678 {
		t.Fatalf("U32 = %x, want 12345678", got)
	}
	if got := r.U16(); got != 0xabcd {
		t.Fatalf("U16 = %x, want abcd", got)
	}
	if got := r.U64(); got != 0x0102030405060708 {
		t.Fatalf("U64 = %x", got)
	}
	if got := r.I32(); got != -42 {
		t.Fatalf("I32 = %d, want -42", got)
	}
	if r.U32() != 1 || r.U32() != 0 {
		t.Fatal("BoolU32 roundtrip mismatch")
	}
	if got := r.Str(64); got != "hello" {
		t.Fatalf("Str = %q, want hello", got)
	}
	list := r.Strings(8, 64)
	if len(list) != 2 || list[0] != "a" || list[1] != "bb" {
		t.Fatalf("Strings = %v bad=%v", list, r.Bad())
	}
	if got := r.FixedStr(5); got != "abcd\x00" {
		t.Fatalf("FixedStr = %q bad=%v", got, r.Bad())
	}
	if got := r.U8(); got != 0x7f {
		t.Fatalf("U8 = %x, want 7f", got)
	}
	if got := string(r.Slice(3)); got != "raw" {
		t.Fatalf("Slice = %q, want raw", got)
	}
	if got := string(r.Slice(4)); got != "1234" || !r.Done() {
		t.Fatalf("FixedBytes = %q done=%v bad=%v", got, r.Done(), r.Bad())
	}

	trunc := NewReader(w.Buf[:3], 0)
	_ = trunc.U32()
	if !trunc.Bad() {
		t.Fatal("expected truncated U32 to mark reader bad")
	}
}
