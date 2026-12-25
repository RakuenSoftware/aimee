package postgres

import (
	"context"
	"errors"
	"fmt"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgxpool"
)

// --- schema history ----------------------------------------------------------

// The ledger. Owned by this module because it is the store's record of what has
// been done to it, not any one client's: aimee records as "db1", and a second
// client with its own tables records under its own owner without either of them
// being able to see or renumber the other's history.
//
// NAMED schema_migrations because that is what was already written down. Nothing
// had ever created this table -- the stage that owns it did not exist -- so the
// only statement of its name was the end-to-end probe's
// "SELECT count(*) FROM schema_migrations WHERE owner='db1'", written against a
// contract rather than against a database. Choosing a different name here would
// have made that probe wrong about a table it was waiting for.
const versionTableDDL = `
CREATE TABLE IF NOT EXISTS schema_migrations (
    owner       TEXT   NOT NULL,
    version     BIGINT NOT NULL,
    checksum    TEXT   NOT NULL,
    applied_at  TIMESTAMPTZ NOT NULL DEFAULT now(),
    PRIMARY KEY (owner, version)
);
-- Default application-table grants must not grant authority over the ledger.
-- Reconcile existing installations too, under the same bootstrap lock. Only
-- the table owner retains direct privileges; all ledger operations already use
-- the migration capability, including reads. Role membership remains a deploy
-- responsibility: runtime must not inherit the owner role.
DO $ledger_acl$
DECLARE recipient record;
BEGIN
    FOR recipient IN
        SELECT DISTINCT acl.grantee
        FROM pg_catalog.pg_class AS relation,
             LATERAL pg_catalog.aclexplode(relation.relacl) AS acl
        WHERE relation.oid = 'schema_migrations'::regclass
          AND acl.grantee <> relation.relowner
    LOOP
        EXECUTE format('REVOKE ALL ON TABLE schema_migrations FROM %s',
            CASE WHEN recipient.grantee = 0 THEN 'PUBLIC'
                 ELSE quote_ident(pg_catalog.pg_get_userbyid(recipient.grantee)) END);
    END LOOP;
END
$ledger_acl$`

// Shared with the native knowledge-schema bootstrap. A row lock cannot guard
// an empty ledger, and CREATE TABLE IF NOT EXISTS is not safe against concurrent
// catalog creation. Acquire this database-wide transaction lock before either
// DDL or history reads. Runtime queries never acquire it.
const schemaMigrationLockSQL = "SELECT pg_catalog.pg_advisory_xact_lock(pg_catalog.hashtext('aimee:db:schema'))"

func rollbackSchemaTransaction(tx pgx.Tx) {
	// The request may have expired while waiting for the schema lock. Releasing
	// the transaction must not inherit that cancelled context or retain a lease.
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	_ = tx.Rollback(ctx)
}

func beginSchemaTransaction(ctx context.Context, pool *pgxpool.Pool) (pgx.Tx, error) {
	tx, err := pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, schemaMigrationLockSQL); err != nil {
		rollbackSchemaTransaction(tx)
		return nil, err
	}
	if _, err := tx.Exec(ctx, versionTableDDL); err != nil {
		rollbackSchemaTransaction(tx)
		return nil, err
	}
	return tx, nil
}

func (h *sqlHandler) currentVersion(ctx context.Context, pool *pgxpool.Pool, r *reader) ([]byte, ring.ModuleStatus) {
	owner, err := r.str()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	tx, err := beginSchemaTransaction(ctx, pool)
	if err != nil {
		return failure(err, "current_version"), ring.ModuleStatusOK
	}
	defer rollbackSchemaTransaction(tx)
	var version int64
	var checksum string
	err = tx.QueryRow(ctx,
		`SELECT version, checksum FROM schema_migrations
		  WHERE owner = $1 ORDER BY version DESC LIMIT 1`, owner).
		Scan(&version, &checksum)
	if err != nil && !errors.Is(err, pgx.ErrNoRows) {
		return failure(err, "current_version"), ring.ModuleStatusOK
	}
	if err := tx.Commit(ctx); err != nil {
		return failure(err, "current_version"), ring.ModuleStatusOK
	}
	// No rows is a fresh database, which answers 0 rather than failing. That is
	// the ordinary first start, not an error.
	w := &writer{}
	w.header(statusOK, "", "")
	w.u64(uint64(version))
	w.str(checksum)
	return w.buf, ring.ModuleStatusOK
}

// migrate applies one versioned change and records it, in ONE transaction.
//
// The two must not be separable. A schema applied without its ledger row runs
// again on the next start and fails on an object that already exists; a ledger
// row without its schema silently claims work that never happened, which is the
// worse of the two because nothing ever retries it.
func (h *sqlHandler) migrate(ctx context.Context, pool *pgxpool.Pool, r *reader) ([]byte, ring.ModuleStatus) {
	owner, err := r.str()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	version, err := r.u64()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	claimed, err := r.str()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	count, err := r.u32()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if count > maxArgs {
		return refuse(statusLimitExceeded, "",
			fmt.Sprintf("%d statements exceeds %d", count, maxArgs)), ring.ModuleStatusOK
	}
	statements := make([]string, 0, count)
	for i := uint32(0); i < count; i++ {
		s, err := r.str()
		if err != nil {
			return nil, ring.ModuleStatusInvalidRequest
		}
		if len(s) > maxStatementBytes {
			return refuse(statusLimitExceeded, "",
				fmt.Sprintf("migration statement of %d bytes exceeds %d",
					len(s), maxStatementBytes)), ring.ModuleStatusOK
		}
		statements = append(statements, s)
	}

	// RECOMPUTED, never recorded as handed over. Trusting the client's checksum
	// would defeat the check: the point is to notice when the statements changed
	// under a version that was already applied, and a client sending both would
	// send a matching pair either way.
	sum := checksumOf(statements)
	if sum != claimed {
		return refuse(statusFailed, "",
				fmt.Sprintf("migration %s v%d: the checksum does not match the statements "+
					"sent (recomputed %s, was told %s)", owner, version, sum, claimed)),
			ring.ModuleStatusOK
	}

	tx, err := beginSchemaTransaction(ctx, pool)
	if err != nil {
		return failure(err, "migrate"), ring.ModuleStatusOK
	}
	defer rollbackSchemaTransaction(tx)

	// Ordering and replay, decided inside the transaction so two modules
	// starting together cannot both pass the check and both apply.
	var applied int64
	var appliedSum string
	err = tx.QueryRow(ctx,
		`SELECT version, checksum FROM schema_migrations
		  WHERE owner = $1 ORDER BY version DESC LIMIT 1 FOR UPDATE`, owner).
		Scan(&applied, &appliedSum)
	if err != nil && !errors.Is(err, pgx.ErrNoRows) {
		return failure(err, "migrate"), ring.ModuleStatusOK
	}

	var recordedSum string
	err = tx.QueryRow(ctx,
		`SELECT checksum FROM schema_migrations WHERE owner = $1 AND version = $2`,
		owner, int64(version)).Scan(&recordedSum)
	switch {
	case err == nil:
		// Already applied. Same statements is a replay and succeeds; different
		// statements is a rewritten migration, which is refused -- the database
		// cannot be made to match it without knowing what the old one did.
		if recordedSum != sum {
			return refuse(statusFailed, "",
				fmt.Sprintf("migration %s v%d was applied with checksum %s and now "+
					"hashes to %s: an applied migration may not be edited",
					owner, version, recordedSum, sum)), ring.ModuleStatusOK
		}
		// A replay executes no domain DDL, but bootstrap may have repaired
		// legacy ledger grants. Do not roll that repair back on success.
		if err := tx.Commit(ctx); err != nil {
			return failure(err, "migrate"), ring.ModuleStatusOK
		}
		w := &writer{}
		w.header(statusOK, "", "")
		return w.buf, ring.ModuleStatusOK
	case !errors.Is(err, pgx.ErrNoRows):
		return failure(err, "migrate"), ring.ModuleStatusOK
	}

	if int64(version) != applied+1 {
		return refuse(statusFailed, "",
			fmt.Sprintf("migration %s v%d cannot apply at version %d: the history is "+
				"append-only and has no gaps", owner, version, applied)), ring.ModuleStatusOK
	}

	for i, s := range statements {
		if _, err := tx.Exec(ctx, s); err != nil {
			return failure(fmt.Errorf("statement %d of %d: %w", i+1, len(statements), err),
				"migrate"), ring.ModuleStatusOK
		}
	}
	if _, err := tx.Exec(ctx,
		`INSERT INTO schema_migrations (owner, version, checksum) VALUES ($1, $2, $3)`,
		owner, int64(version), sum); err != nil {
		return failure(err, "migrate"), ring.ModuleStatusOK
	}
	if err := tx.Commit(ctx); err != nil {
		return failure(err, "migrate"), ring.ModuleStatusOK
	}
	w := &writer{}
	w.header(statusOK, "", "")
	return w.buf, ring.ModuleStatusOK
}
