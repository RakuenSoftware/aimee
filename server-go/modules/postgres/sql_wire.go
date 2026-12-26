package postgres

import (
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgconn"
	"github.com/jackc/pgx/v5/pgtype"
)

// --- replies -----------------------------------------------------------------

var errResultTooLarge = errors.New("the result set exceeds what the wire carries")
var errTooManyArgs = errors.New("too many arguments")

// refuse builds a reply the client reads as a refusal it can act on.
func refuse(status uint32, sqlstate, message string) []byte {
	w := &writer{}
	w.header(status, sqlstate, message)
	return w.buf
}

// failure turns a driver error into a reply, keeping the SQLSTATE.
//
// THE SQLSTATE IS THE POINT. A unique violation is a replay, a foreign-key
// violation is a caller error, and a dropped connection is an outage; the client
// classifies on exactly these codes, and collapsing them into "failed" is what
// the store did before this contract existed.
func failure(err error, op string) []byte {
	var pgErr *pgconn.PgError
	if errors.As(err, &pgErr) {
		return refuse(statusFailed, pgErr.Code, pgErr.Message)
	}
	return refuse(statusFailed, "", fmt.Sprintf("%s: %v", op, err))
}

// encodeRows frames a result set: width, count, then width*count typed cells.
//
// REFUSES RATHER THAN TRUNCATES over the ceiling. A caller handed a capped set
// could not tell it from a complete one and would record the cap as fact.
func encodeRows(rows pgx.Rows) ([]byte, error) {
	defer rows.Close()

	fields := rows.FieldDescriptions()
	width := len(fields)

	w := &writer{buf: make([]byte, 0, 1024)}
	w.header(statusOK, "", "")
	w.u32(uint32(width))
	countOffset := len(w.buf)
	w.u32(0)

	count := 0
	for rows.Next() {
		values, err := rows.Values()
		if err != nil {
			return nil, err
		}
		count++
		if count > maxRowsPerReply {
			return nil, fmt.Errorf("%w: over %d rows", errResultTooLarge, maxRowsPerReply)
		}
		for _, v := range values {
			if err := w.value(v); err != nil {
				return nil, err
			}
		}
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	binary.LittleEndian.PutUint32(w.buf[countOffset:countOffset+4], uint32(count))
	return w.buf, nil
}

// --- framing -----------------------------------------------------------------

type writer struct{ buf []byte }

func (w *writer) u32(v uint32) {
	var b [4]byte
	binary.LittleEndian.PutUint32(b[:], v)
	w.buf = append(w.buf, b[:]...)
}

func (w *writer) u64(v uint64) {
	var b [8]byte
	binary.LittleEndian.PutUint64(b[:], v)
	w.buf = append(w.buf, b[:]...)
}

func (w *writer) str(s string) {
	w.u32(uint32(len(s)))
	w.buf = append(w.buf, s...)
}

// header is the three fields every reply starts with, in every case including
// success. The client reads them unconditionally.
func (w *writer) header(status uint32, sqlstate, message string) {
	w.u32(status)
	w.str(sqlstate)
	w.str(message)
}

// value writes one result cell.
//
// The type set is shared with arguments, and the mapping from PostgreSQL's
// types is where a store wire usually goes wrong: a BOOLEAN sent as text reads
// as false through atoi, including every row whose default is true. Each branch
// below sends what the column actually is.
func (w *writer) value(v any) error {
	switch t := v.(type) {
	case nil:
		w.buf = append(w.buf, valNull)
	case string:
		if len(t) > maxCellBytes {
			return fmt.Errorf("%w: a cell of %d bytes", errResultTooLarge, len(t))
		}
		w.buf = append(w.buf, valText)
		w.str(t)
	case bool:
		w.buf = append(w.buf, valBool)
		if t {
			w.buf = append(w.buf, 1)
		} else {
			w.buf = append(w.buf, 0)
		}
	case int16:
		w.buf = append(w.buf, valInt)
		w.u64(uint64(int64(t)))
	case int32:
		w.buf = append(w.buf, valInt)
		w.u64(uint64(int64(t)))
	case int64:
		w.buf = append(w.buf, valInt)
		w.u64(uint64(t))
	case float32:
		w.buf = append(w.buf, valFloat)
		w.u64(math.Float64bits(float64(t)))
	case float64:
		w.buf = append(w.buf, valFloat)
		w.u64(math.Float64bits(t))
	case []byte:
		if t == nil {
			w.buf = append(w.buf, valNull)
			return nil
		}
		if len(t) > maxCellBytes {
			return fmt.Errorf("%w: a cell of %d bytes", errResultTooLarge, len(t))
		}
		w.buf = append(w.buf, valBytes)
		w.u32(uint32(len(t)))
		w.buf = append(w.buf, t...)
	case pgtype.Numeric:
		// NUMERIC arrives for money columns and for SUM() over them. The wire
		// has no decimal type, and every consumer of these columns reads them
		// into a double, so the conversion to float64 happens somewhere
		// regardless -- here, where it can be seen, rather than silently.
		if !t.Valid {
			w.buf = append(w.buf, valNull)
			return nil
		}
		f, err := t.Float64Value()
		if err != nil {
			return fmt.Errorf("the store cannot represent a NUMERIC as a float: %w", err)
		}
		w.buf = append(w.buf, valFloat)
		w.u64(math.Float64bits(f.Float64))
	case time.Time:
		// AS TEXT, in RFC3339 with nanoseconds, because the wire has no time
		// type and inventing one would need agreement from the other side. The
		// families read timestamps as strings today, so this is what they
		// expect; a time type would be a wire change, not a local decision.
		w.buf = append(w.buf, valText)
		w.str(t.Format(time.RFC3339Nano))
	case []string:
		if len(t) > maxArgs {
			return fmt.Errorf("%w: an array of %d", errResultTooLarge, len(t))
		}
		w.buf = append(w.buf, valTextArray)
		w.u32(uint32(len(t)))
		for _, s := range t {
			w.str(s)
		}
	default:
		// Deliberately an error rather than a fmt.Sprint fallback. A stringified
		// value looks like a working column until something reads it back as a
		// number, and then the wrong answer has already been stored.
		return fmt.Errorf("the store cannot send a %T over the wire", v)
	}
	return nil
}

type reader struct {
	buf       []byte
	at        int
	cellLimit int // zero keeps the ordinary SQL stage limit
}

func (r *reader) cellBytes() int {
	if r.cellLimit > 0 {
		return r.cellLimit
	}
	return maxCellBytes
}

var errShort = errors.New("the frame ended early")

func (r *reader) u32() (uint32, error) {
	if r.at+4 > len(r.buf) {
		return 0, errShort
	}
	v := binary.LittleEndian.Uint32(r.buf[r.at:])
	r.at += 4
	return v, nil
}

func (r *reader) u64() (uint64, error) {
	if r.at+8 > len(r.buf) {
		return 0, errShort
	}
	v := binary.LittleEndian.Uint64(r.buf[r.at:])
	r.at += 8
	return v, nil
}

func (r *reader) byte1() (uint8, error) {
	if r.at+1 > len(r.buf) {
		return 0, errShort
	}
	v := r.buf[r.at]
	r.at++
	return v, nil
}

func (r *reader) str() (string, error) {
	return r.strLimit(r.cellBytes())
}

func (r *reader) strLimit(limit int) (string, error) {
	n, err := r.u32()
	if err != nil {
		return "", err
	}
	if uint64(n) > uint64(limit) || r.at+int(n) > len(r.buf) {
		return "", errShort
	}
	s := string(r.buf[r.at : r.at+int(n)])
	r.at += int(n)
	return s, nil
}

func (r *reader) blob() ([]byte, error) {
	n, err := r.u32()
	if err != nil {
		return nil, err
	}
	if uint64(n) > uint64(r.cellBytes()) || uint64(r.at)+uint64(n) > uint64(len(r.buf)) {
		return nil, errShort
	}
	b := make([]byte, n)
	copy(b, r.buf[r.at:r.at+int(n)])
	r.at += int(n)
	return b, nil
}

// args reads the argument list a statement carries.
func (r *reader) args() ([]any, error) {
	n, err := r.u32()
	if err != nil {
		return nil, err
	}
	if n > maxArgs {
		return nil, fmt.Errorf("%w: %d arguments exceeds %d", errTooManyArgs, n, maxArgs)
	}
	out := make([]any, 0, n)
	for i := uint32(0); i < n; i++ {
		v, err := r.value()
		if err != nil {
			return nil, err
		}
		out = append(out, v)
	}
	return out, nil
}

// value reads one typed argument. NULL becomes a nil any, which pgx binds as
// SQL NULL -- distinct from an empty string, which these tables rely on.
func (r *reader) value() (any, error) {
	kind, err := r.byte1()
	if err != nil {
		return nil, err
	}
	switch kind {
	case valNull:
		return nil, nil
	case valText:
		return r.str()
	case valInt:
		u, err := r.u64()
		return int64(u), err
	case valFloat:
		u, err := r.u64()
		return math.Float64frombits(u), err
	case valBool:
		b, err := r.byte1()
		return b != 0, err
	case valBytes:
		return r.blob()
	case valTextArray:
		n, err := r.u32()
		if err != nil {
			return nil, err
		}
		if n > maxArgs {
			return nil, fmt.Errorf("%w: an array of %d", errTooManyArgs, n)
		}
		out := make([]string, 0, n)
		for i := uint32(0); i < n; i++ {
			s, err := r.str()
			if err != nil {
				return nil, err
			}
			out = append(out, s)
		}
		return out, nil
	default:
		return nil, fmt.Errorf("unknown value type %d", kind)
	}
}
