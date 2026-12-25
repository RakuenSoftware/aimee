package families

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

type colKind = famutil.ColKind
type col = famutil.Col

const (
	kText      = famutil.KText
	kInt       = famutil.KInt
	kFloat     = famutil.KFloat
	kStamp     = famutil.KStamp
	kNullStamp = famutil.KNullStamp
	kBoolInt   = famutil.KBoolInt
)

func text(name string, set bool) col    { return famutil.Text(name, set) }
func num(name string, set bool) col     { return famutil.Num(name, set) }
func real_(name string, set bool) col   { return famutil.Real(name, set) }
func boolint(name string, set bool) col { return famutil.BoolInt(name, set) }

func selectList(cols []col) string { return famutil.SelectList(cols) }

func readOne(ctx context.Context, q store.Queryer, sql string, cols []col,
	args ...any) (uint32, []string, error) {
	return famutil.ReadOne(ctx, q, sql, cols, args...)
}

func readMany(ctx context.Context, q store.Queryer, sql string, cols []col,
	args ...any) (uint32, []string, error) {
	return famutil.ReadMany(ctx, q, sql, cols, args...)
}

func scalar(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	return famutil.Scalar(ctx, q, sql, args...)
}

func likeContains(query string) string { return famutil.LikeContains(query) }
func likePrefix(prefix string) string  { return famutil.LikePrefix(prefix) }

func collectStrings(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	return famutil.CollectStrings(ctx, q, sql, args...)
}
