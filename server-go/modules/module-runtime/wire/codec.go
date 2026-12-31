package wire

import "encoding/binary"

// Reader is a bounds-checked little-endian binary reader for module wire
// payloads. Once any read fails or violates a caller-supplied ceiling, Bad
// latches true and every subsequent read returns a zero value.
type Reader struct {
	buf []byte
	at  int
	bad bool
}

// NewReader constructs a Reader starting at offset start within buf.
func NewReader(buf []byte, start int) *Reader {
	if start < 0 || start > len(buf) {
		return &Reader{buf: buf, bad: true}
	}
	return &Reader{buf: buf, at: start}
}

func (r *Reader) Bad() bool { return r.bad }

func (r *Reader) Done() bool { return !r.bad && r.at == len(r.buf) }

func (r *Reader) Remaining() int { return len(r.buf) - r.at }

func (r *Reader) U16() uint16 {
	if r.bad || r.at+2 > len(r.buf) {
		r.bad = true
		return 0
	}
	v := binary.LittleEndian.Uint16(r.buf[r.at : r.at+2])
	r.at += 2
	return v
}

func (r *Reader) U32() uint32 {
	if r.bad || r.at+4 > len(r.buf) {
		r.bad = true
		return 0
	}
	v := binary.LittleEndian.Uint32(r.buf[r.at : r.at+4])
	r.at += 4
	return v
}

func (r *Reader) Count(max int) int {
	n := int(r.U32())
	if r.bad || n < 0 || n > max {
		r.bad = true
		return 0
	}
	return n
}

func (r *Reader) FixedStr(n int) string {
	if r.bad || n < 0 || r.at+n > len(r.buf) {
		r.bad = true
		return ""
	}
	s := string(r.buf[r.at : r.at+n])
	r.at += n
	return s
}

func (r *Reader) Str(maxLen int) string {
	n := r.Count(maxLen)
	if r.bad {
		return ""
	}
	return r.FixedStr(n)
}

func (r *Reader) Strings(maxCount, maxStrLen int) []string {
	n := r.Count(maxCount)
	if r.bad || n == 0 {
		return nil
	}
	out := make([]string, 0, n)
	for i := 0; i < n; i++ {
		out = append(out, r.Str(maxStrLen))
		if r.bad {
			return nil
		}
	}
	return out
}

// Writer appends little-endian primitives and length-prefixed strings.
type Writer struct {
	Buf []byte
}

func (w *Writer) U32(v uint32) {
	var b [4]byte
	binary.LittleEndian.PutUint32(b[:], v)
	w.Buf = append(w.Buf, b[:]...)
}

func (w *Writer) Str(s string) {
	w.U32(uint32(len(s)))
	w.Buf = append(w.Buf, s...)
}

func (w *Writer) Strings(items []string) {
	w.U32(uint32(len(items)))
	for _, s := range items {
		w.Str(s)
	}
}
