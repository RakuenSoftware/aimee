package famutil

import (
	"context"
	"strings"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// ColKind describes how a table column is projected onto and parsed from the
// fields-v2 wire representation.
type ColKind uint8

const (
	KText ColKind = iota
	KInt
	KFloat
	KStamp     // NOT NULL timestamptz, rendered to the wire's spelling
	KNullStamp // nullable timestamptz; NULL is '' on the wire
	KBoolInt   // boolean column carried as 0/1, which is what the wire has
)

// Col describes a single column in a wide entity's wire projection.
type Col struct {
	Name string
	Kind ColKind
	// Set marks a column the entity's update writes.
	Set bool
}

func Text(name string, set bool) Col    { return Col{Name: name, Kind: KText, Set: set} }
func Num(name string, set bool) Col     { return Col{Name: name, Kind: KInt, Set: set} }
func Real(name string, set bool) Col    { return Col{Name: name, Kind: KFloat, Set: set} }
func BoolInt(name string, set bool) Col { return Col{Name: name, Kind: KBoolInt, Set: set} }

// SelectList renders the columns for a read: timestamps become the wire's text
// spelling in SQL, everything else is scanned in its own type.
func SelectList(cols []Col) string {
	parts := make([]string, len(cols))
	for i, c := range cols {
		switch c.Kind {
		case KBoolInt:
			parts[i] = c.Name + `::int`
		case KStamp:
			parts[i] = `to_char(` + c.Name + ` AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS')`
		case KNullStamp:
			parts[i] = `coalesce(to_char(` + c.Name +
				` AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'), '')`
		default:
			parts[i] = c.Name
		}
	}
	return strings.Join(parts, ", ")
}

type rowScanner struct {
	cols   []Col
	texts  []string
	ints   []int64
	floats []float64
	dest   []any
}

func newRowScanner(cols []Col) rowScanner {
	rs := rowScanner{
		cols: cols,
		dest: make([]any, len(cols)),
	}
	var nText, nInt, nFloat int
	for _, c := range cols {
		switch c.Kind {
		case KInt:
			nInt++
		case KFloat:
			nFloat++
		default:
			nText++
		}
	}
	if nText > 0 {
		rs.texts = make([]string, nText)
	}
	if nInt > 0 {
		rs.ints = make([]int64, nInt)
	}
	if nFloat > 0 {
		rs.floats = make([]float64, nFloat)
	}
	var ti, ii, fi int
	for i, c := range cols {
		switch c.Kind {
		case KInt:
			rs.dest[i] = &rs.ints[ii]
			ii++
		case KFloat:
			rs.dest[i] = &rs.floats[fi]
			fi++
		default:
			rs.dest[i] = &rs.texts[ti]
			ti++
		}
	}
	return rs
}

func (rs *rowScanner) appendRow(cells []string, scan func(...any) error) ([]string, error) {
	if err := scan(rs.dest...); err != nil {
		return nil, err
	}
	var ti, ii, fi int
	for _, c := range rs.cols {
		switch c.Kind {
		case KInt:
			cells = append(cells, store.I64toa(rs.ints[ii]))
			ii++
		case KFloat:
			cells = append(cells, store.Ftoa(rs.floats[fi]))
			fi++
		default:
			cells = append(cells, rs.texts[ti])
			ti++
		}
	}
	return cells, nil
}

// ScanRow reads one row into the cells the wire carries.
func ScanRow(cols []Col, scan func(...any) error) ([]string, error) {
	rs := newRowScanner(cols)
	return rs.appendRow(make([]string, 0, len(cols)), scan)
}

// UpdateSQL builds the UPDATE for the columns the entity writes, with the row's
// id as the last parameter.
func UpdateSQL(table string, cols []Col, touchUpdatedAt bool) string {
	sets := make([]string, 0, len(cols)+1)
	n := 0
	for _, c := range cols {
		if !c.Set {
			continue
		}
		n++
		sets = append(sets, c.Name+" = $"+store.Itoa(n))
	}
	if touchUpdatedAt {
		sets = append(sets, "updated_at = now()")
	}
	return "UPDATE " + table + " SET " + strings.Join(sets, ", ") +
		" WHERE id = $" + store.Itoa(n+1)
}

// UpdateArgs converts the request fields for the columns the update writes.
func UpdateArgs(cols []Col, fields []string) ([]any, bool) {
	args := make([]any, 0, len(cols))
	for i, c := range cols {
		if !c.Set {
			continue
		}
		switch c.Kind {
		case KInt:
			v, ok := store.Atoi64(fields[i])
			if !ok {
				return nil, false
			}
			args = append(args, v)
		case KFloat:
			v, ok := store.Atof(fields[i])
			if !ok {
				return nil, false
			}
			args = append(args, v)
		case KNullStamp:
			if fields[i] == "" {
				args = append(args, nil)
			} else {
				args = append(args, fields[i])
			}
		default:
			args = append(args, fields[i])
		}
	}
	return args, true
}

// ReadOne runs a single-row read projecting cols onto fields-v2 cells.
func ReadOne(ctx context.Context, q store.Queryer, sql string, cols []Col,
	args ...any) (uint32, []string, error) {
	cells, err := ScanRow(cols, q.QueryRow(ctx, sql, args...).Scan)
	switch {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// ReadMany runs a multi-row read projecting cols onto flat fields-v2 cells.
func ReadMany(ctx context.Context, q store.Queryer, sql string, cols []Col,
	args ...any) (uint32, []string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	rs := newRowScanner(cols)
	cells := make([]string, 0, len(cols)*16)
	for rows.Next() {
		cells, err = rs.appendRow(cells, rows.Scan)
		if err != nil {
			return 0, nil, err
		}
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	if len(cells) == 0 {
		return store.StatusOK, nil, nil
	}
	return store.StatusOK, cells, nil
}

// Scalar runs a single int64 scalar query.
func Scalar(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	var n int64
	if err := q.QueryRow(ctx, sql, args...).Scan(&n); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(n)}, nil
}
