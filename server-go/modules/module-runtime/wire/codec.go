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

func (r *Reader) U8() byte {
	if r.bad || r.at+1 > len(r.buf) {
		r.bad = true
		return 0
	}
	v := r.buf[r.at]
	r.at++
	return v
}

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

func (r *Reader) I32() int32 { return int32(r.U32()) }

func (r *Reader) U64() uint64 {
	if r.bad || r.at+8 > len(r.buf) {
		r.bad = true
		return 0
	}
	v := binary.LittleEndian.Uint64(r.buf[r.at : r.at+8])
	r.at += 8
	return v
}

func (r *Reader) Skip(n int) {
	if r.bad || n < 0 || r.at+n > len(r.buf) {
		r.bad = true
		return
	}
	r.at += n
}

func (r *Reader) Count(max int) int {
	n := int(r.U32())
	if r.bad || n < 0 || n > max {
		r.bad = true
		return 0
	}
	return n
}

func (r *Reader) Slice(n int) []byte {
	if r.bad || n < 0 || r.at+n > len(r.buf) {
		r.bad = true
		return nil
	}
	b := r.buf[r.at : r.at+n]
	r.at += n
	return b
}

func (r *Reader) FixedStr(n int) string {
	b := r.Slice(n)
	if r.bad {
		return ""
	}
	return string(b)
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

// NewWriter returns a Writer with preallocated capacity capHint.
func NewWriter(capHint int) Writer {
	if capHint <= 0 {
		return Writer{}
	}
	return Writer{Buf: make([]byte, 0, capHint)}
}

func (w *Writer) U8(v byte) {
	w.Buf = append(w.Buf, v)
}

func (w *Writer) U16(v uint16) {
	w.Buf = binary.LittleEndian.AppendUint16(w.Buf, v)
}

func (w *Writer) U32(v uint32) {
	w.Buf = binary.LittleEndian.AppendUint32(w.Buf, v)
}

func (w *Writer) PatchU32(offset int, v uint32) {
	binary.LittleEndian.PutUint32(w.Buf[offset:offset+4], v)
}

func (w *Writer) I32(v int32) { w.U32(uint32(v)) }

func (w *Writer) U64(v uint64) {
	w.Buf = binary.LittleEndian.AppendUint64(w.Buf, v)
}

func (w *Writer) BoolU32(b bool) {
	if b {
		w.U32(1)
	} else {
		w.U32(0)
	}
}

func (w *Writer) Bytes(p []byte) {
	w.Buf = append(w.Buf, p...)
}

func (w *Writer) FixedBytes(p []byte, width int) {
	if width <= 0 {
		return
	}
	start := len(w.Buf)
	end := start + width
	if cap(w.Buf) >= end {
		w.Buf = w.Buf[:end]
		clear(w.Buf[start:end])
	} else {
		grown := make([]byte, end, max(end, cap(w.Buf)*2))
		copy(grown, w.Buf)
		w.Buf = grown
	}
	if len(p) > width {
		p = p[:width]
	}
	copy(w.Buf[start:end], p)
}

func (w *Writer) Str(s string) {
	w.U32(uint32(len(s)))
	w.Buf = append(w.Buf, s...)
}

func (w *Writer) FixedStr(s string, width int) {
	if width <= 0 {
		return
	}
	start := len(w.Buf)
	end := start + width
	if cap(w.Buf) >= end {
		w.Buf = w.Buf[:end]
		clear(w.Buf[start:end])
	} else {
		grown := make([]byte, end, max(end, cap(w.Buf)*2))
		copy(grown, w.Buf)
		w.Buf = grown
	}
	if len(s) > width-1 {
		s = s[:width-1]
	}
	copy(w.Buf[start:end], s)
}

func (w *Writer) Strings(items []string) {
	w.U32(uint32(len(items)))
	for _, s := range items {
		w.Str(s)
	}
}
