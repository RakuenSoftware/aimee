// Package famutil provides pure SQL and wire-field helpers shared across the
// aimee store family subpackages.
package famutil

import (
	"context"
	"strings"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// ListMax is the shared upper bound on bounded list queries across families.
const ListMax = 512

// LikeContains escapes LIKE wildcards and wraps query for substring matching.
func LikeContains(query string) string {
	escaped := strings.ReplaceAll(query, `\`, `\\`)
	escaped = strings.ReplaceAll(escaped, "%", `\%`)
	escaped = strings.ReplaceAll(escaped, "_", `\_`)
	return "%" + escaped + "%"
}

// LikePrefix escapes LIKE wildcards and appends % for prefix matching.
func LikePrefix(prefix string) string {
	escaped := strings.ReplaceAll(prefix, `\`, `\\`)
	escaped = strings.ReplaceAll(escaped, "%", `\%`)
	escaped = strings.ReplaceAll(escaped, "_", `\_`)
	return escaped + "%"
}

// BoundedMax parses a positive list limit bounded by ListMax.
func BoundedMax(field string) (int, bool) {
	max, ok := store.Atoi(field)
	if !ok || max <= 0 || max > ListMax {
		return 0, false
	}
	return max, true
}

// CollectIDs queries a single int64 column and formats each row as a wire cell.
func CollectIDs(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	var cells []string
	for rows.Next() {
		var id int64
		if err := rows.Scan(&id); err != nil {
			return 0, nil, err
		}
		cells = append(cells, store.I64toa(id))
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// CollectStrings queries a single string column and returns each row as a cell.
func CollectStrings(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	var cells []string
	for rows.Next() {
		var value string
		if err := rows.Scan(&value); err != nil {
			return 0, nil, err
		}
		cells = append(cells, value)
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// Collect runs a multi-column query and concatenates each scanned row into a
// flat fields-v2 cell slice.
func Collect(ctx context.Context, q store.Queryer, sql string, width int,
	read func(func(...any) error) ([]string, error), args ...any) (uint32, []string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	cells := make([]string, 0, width*8)
	for rows.Next() {
		row, err := read(rows.Scan)
		if err != nil {
			return 0, nil, err
		}
		cells = append(cells, row...)
	}
	if err := rows.Err(); err != nil {
		// Reported rather than returning a short list: on this wire a partial
		// list is indistinguishable from a complete one.
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// TouchedOrMissing runs a mutation and maps zero affected rows to StatusMissing.
func TouchedOrMissing(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	tag, err := q.Exec(ctx, sql, args...)
	if err != nil {
		return store.StatusFailed, nil, err
	}
	if tag.RowsAffected() == 0 {
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, nil, nil
}
