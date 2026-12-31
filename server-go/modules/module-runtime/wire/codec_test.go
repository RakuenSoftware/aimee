package wire

import "testing"

func TestReaderWriterRoundTrip(t *testing.T) {
	var w Writer
	w.U32(0x12345678)
	w.Str("hello")
	w.U32(2)
	w.Str("a")
	w.Str("bb")

	r := NewReader(w.Buf, 0)
	if got := r.U32(); got != 0x12345678 {
		t.Fatalf("U32 = %x, want 12345678", got)
	}
	if got := r.Str(64); got != "hello" {
		t.Fatalf("Str = %q, want hello", got)
	}
	list := r.Strings(8, 64)
	if len(list) != 2 || list[0] != "a" || list[1] != "bb" || !r.Done() {
		t.Fatalf("Strings = %v done=%v bad=%v", list, r.Done(), r.Bad())
	}

	trunc := NewReader(w.Buf[:3], 0)
	_ = trunc.U32()
	if !trunc.Bad() {
		t.Fatal("expected truncated U32 to mark reader bad")
	}
}
