package postgres

import (
	"context"
	"errors"
	"fmt"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/jackc/pgx/v5/pgxpool"
)

// --- the shared pool ---------------------------------------------------------

// The SQL stage's pool, which is NOT the health probe's.
//
// Two pools in one process, on purpose and documented in both places: the probe
// keeps its own two connections precisely so it can still answer "can this
// process reach its database" when the shared pool is what is broken. A probe
// reporting on the pool it borrows reads healthy right up until it cannot
// answer at all.
var (
	sqlPoolMu        sync.Mutex
	sqlPool          *pgxpool.Pool
	sqlPoolPtr       atomic.Pointer[pgxpool.Pool]
	migrationPoolMu  sync.Mutex
	migrationPool    *pgxpool.Pool
	migrationPoolPtr atomic.Pointer[pgxpool.Pool]
)

func parseStoreConfig(dsn string) (*pgxpool.Config, error) {
	return parseStoreConfigFor("AIMEE_STORE_URL", dsn)
}

func parseStoreConfigFor(name, dsn string) (*pgxpool.Config, error) {
	config, err := pgxpool.ParseConfig(dsn)
	if err != nil {
		// Parse errors can contain the original DSN, including its password.
		return nil, fmt.Errorf("postgres: %s is not a valid DSN", name)
	}
	return config, nil
}

func parseMigrationConfig(migrationDSN, runtimeDSN string) (*pgxpool.Config, error) {
	config, err := parseStoreConfigFor("AIMEE_STORE_MIGRATION_URL", migrationDSN)
	if err != nil {
		return nil, err
	}
	runtime, err := parseStoreConfigFor("AIMEE_STORE_URL", runtimeDSN)
	if err != nil {
		return nil, err
	}
	if config.ConnConfig.User == runtime.ConnConfig.User {
		return nil, fmt.Errorf("postgres: migration role %q must differ from the runtime role",
			config.ConnConfig.User)
	}
	// Credentials are two capabilities on ONE database. Migrating a different
	// target succeeds deceptively while runtime keeps serving the old schema.
	// Compare configured endpoints, including failover order, without resolving
	// DNS (or printing credentials). Operators must use the same endpoint names.
	mc, rc := config.ConnConfig, runtime.ConnConfig
	if mc.Database != rc.Database || mc.Host != rc.Host || mc.Port != rc.Port || len(mc.Fallbacks) != len(rc.Fallbacks) {
		return nil, errors.New("postgres: migration and runtime DSNs must target the same database and endpoints")
	}
	for i, fallback := range mc.Fallbacks {
		if fallback.Host != rc.Fallbacks[i].Host || fallback.Port != rc.Fallbacks[i].Port {
			return nil, errors.New("postgres: migration and runtime DSNs must use the same failover endpoints")
		}
	}
	for _, key := range []string{"search_path", "options"} {
		if mc.RuntimeParams[key] != rc.RuntimeParams[key] {
			return nil, fmt.Errorf("postgres: migration and runtime DSNs must use the same %s", key)
		}
	}
	return config, nil
}

// SQLPool caches successful initialization. Credentials and TLS files can arrive
// after the first request during startup or upgrade; failed attempts must retry.
func SQLPool(ctx context.Context) (*pgxpool.Pool, error) {
	if pool := sqlPoolPtr.Load(); pool != nil {
		return pool, nil
	}
	sqlPoolMu.Lock()
	defer sqlPoolMu.Unlock()
	if sqlPool != nil {
		sqlPoolPtr.Store(sqlPool)
		return sqlPool, nil
	}
	return initializeSQLPool(ctx)
}

// closeSQLPools releases the runtime SQL and migration pools during graceful
// module shutdown.
func closeSQLPools() {
	sqlPoolMu.Lock()
	if sqlPool != nil {
		sqlPool.Close()
		sqlPool = nil
		sqlPoolPtr.Store(nil)
	}
	sqlPoolMu.Unlock()

	migrationPoolMu.Lock()
	if migrationPool != nil {
		migrationPool.Close()
		migrationPool = nil
		migrationPoolPtr.Store(nil)
	}
	migrationPoolMu.Unlock()
}

func initializeSQLPool(ctx context.Context) (*pgxpool.Pool, error) {
	dsn, credentialErr := storeDSN(ctx, "AIMEE_STORE_URL")
	if credentialErr != nil || dsn == "" {
		return nil, errors.New("postgres: AIMEE_STORE_URL is unset, so the SQL " +
			"stage has no database to serve")
	}
	config, err := parseStoreConfig(dsn)
	if err != nil {
		return nil, err
	}
	// Room for the transaction ceiling plus ordinary traffic. A pool smaller
	// than maxOpenTx would let leaked transactions starve every other
	// caller, which presents as the store hanging rather than as the leak
	// it is.
	if config.MaxConns < maxOpenTx+8 {
		config.MaxConns = maxOpenTx + 8
	}
	// Keep two warm runtime connections open so bursts after short idle periods
	// do not incur a fresh TCP/TLS/Postgres handshake under tight ingress budgets.
	config.MinConns = 2
	config.MaxConnIdleTime = 2 * time.Minute
	if err := validateRuntimeTLS(config); err != nil {
		return nil, err
	}
	pool, err := pgxpool.NewWithConfig(ctx, config)
	if err != nil {
		return nil, fmt.Errorf("postgres: the SQL stage could not open its pool: %w", err)
	}
	sqlPool = pool
	sqlPoolPtr.Store(pool)
	return sqlPool, nil
}

// MigrationPool is deliberately separate from the runtime pool. Schema creation
// and version-ledger writes never travel over AIMEE_STORE_URL, so a compromise of
// the ordinary query path does not inherit DDL authority. Deployments must supply
// a distinct owner DSN and may remove it after startup migration completes.
func MigrationPool(ctx context.Context) (*pgxpool.Pool, error) {
	if pool := migrationPoolPtr.Load(); pool != nil {
		return pool, nil
	}
	migrationPoolMu.Lock()
	defer migrationPoolMu.Unlock()
	if migrationPool != nil {
		migrationPoolPtr.Store(migrationPool)
		return migrationPool, nil
	}
	return initializeMigrationPool(ctx)
}

func initializeMigrationPool(ctx context.Context) (*pgxpool.Pool, error) {
	dsn, credentialErr := storeDSN(ctx, "AIMEE_STORE_MIGRATION_URL")
	if credentialErr != nil || dsn == "" {
		return nil, errors.New("postgres: AIMEE_STORE_MIGRATION_URL is unset")
	}
	runtimeDSN, credentialErr := storeDSN(ctx, "AIMEE_STORE_URL")
	if credentialErr != nil || runtimeDSN == "" {
		return nil, errors.New("postgres: AIMEE_STORE_URL is unset")
	}
	config, err := parseMigrationConfig(dsn, runtimeDSN)
	if err != nil {
		return nil, err
	}
	if err := validateRuntimeTLS(config); err != nil {
		return nil, err
	}
	config.MaxConns = 2
	config.MinConns = 0
	pool, err := pgxpool.NewWithConfig(ctx, config)
	if err != nil {
		return nil, fmt.Errorf("postgres: migration pool initialization failed: %w", err)
	}
	if err := ensureSearchPathSchema(ctx, pool, config); err != nil {
		pool.Close()
		return nil, err
	}
	runtime, err := SQLPool(ctx)
	if err == nil {
		err = validateStoreNamespace(ctx, runtime, pool)
	}
	if err != nil {
		pool.Close()
		return nil, err
	}
	migrationPool = pool
	migrationPoolPtr.Store(pool)
	return migrationPool, nil
}

// Role defaults and the implicit $user search-path entry can resolve identical
// DSN text into different schemas. Check the live resolution before any domain
// migrations, without disclosing credentials or relying on DNS aliases.
func validateStoreNamespace(ctx context.Context, runtime, migration *pgxpool.Pool) error {
	var runtimeDB, migrationDB string
	var runtimeSchemas, migrationSchemas []string
	const query = "SELECT current_database(), current_schemas(false)"
	if err := runtime.QueryRow(ctx, query).Scan(&runtimeDB, &runtimeSchemas); err != nil {
		return errors.New("postgres: cannot verify runtime database namespace")
	}
	if err := migration.QueryRow(ctx, query).Scan(&migrationDB, &migrationSchemas); err != nil {
		return errors.New("postgres: cannot verify migration database namespace")
	}
	if runtimeDB != migrationDB || len(runtimeSchemas) == 0 || !slices.Equal(runtimeSchemas, migrationSchemas) {
		return errors.New("postgres: migration and runtime roles resolve different database namespaces; configure matching search paths and schema usage grants")
	}
	return nil
}

// ensureSearchPathSchema creates the schema the DSN's search_path names.
//
// PostgreSQL does not create a schema because search_path mentions one: it
// resolves unqualified names against what already exists, and CREATE TABLE with
// nothing resolvable fails with 3F000, "no schema has been selected to create
// in". A caller that asks for its own schema is asking for isolation, so give
// it one rather than failing on the first write.
//
// Only the first entry, and only a plain identifier: that is the schema the
// caller means to own. A search_path listing several existing schemas is a
// resolution order, not a request to create anything, and is left alone.
func ensureSearchPathSchema(ctx context.Context, pool *pgxpool.Pool,
	config *pgxpool.Config) error {
	want := config.ConnConfig.RuntimeParams["search_path"]
	if i := strings.IndexByte(want, ','); i >= 0 {
		want = want[:i]
	}
	want = strings.TrimSpace(want)
	if want == "" || want == "public" || !plainIdentifier(want) {
		return nil
	}
	if _, err := pool.Exec(ctx, `CREATE SCHEMA IF NOT EXISTS `+want); err != nil {
		return fmt.Errorf("postgres: could not create the schema search_path names (%s): %w",
			want, err)
	}
	return nil
}

// plainIdentifier reports whether s is safe to interpolate as a schema name.
// Quoting is deliberately not attempted: a name needing it is not one this is
// willing to create on a caller's behalf.
func plainIdentifier(s string) bool {
	if len(s) > 63 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch {
		case c >= 'a' && c <= 'z', c == '_':
		case c >= 'A' && c <= 'Z':
		case c >= '0' && c <= '9' && i > 0:
		default:
			return false
		}
	}
	return s != ""
}
