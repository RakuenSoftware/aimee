package postgres

// The SQL stage: kind 11266, the half of the store contract this module owes.
//
// aimee keeps no database. It serves nineteen families of typed operations and
// reaches PostgreSQL by calling here, so until this file existed the store
// module attached, built its client, found nothing serving 11266, and exited --
// which presented as "the store is absent" on a system where every part had
// been written.
//
// The frame is the one described in server-go/db/store_wire.go, and
// that file is the specification. Nothing here re-derives it: the encodings are
// mirrored deliberately rather than shared, because the two sides are separate
// modules that must be able to version independently, and a shared struct would
// make a wire change look like a refactor. Where the two disagree, store_wire.go
// is right and this is wrong.
//
// WHAT THIS STAGE MAY NOT DO: parse or rewrite SQL. It is a transport with a
// connection pool, a transaction registry and limits. The one exception is
// MIGRATE, which is a separate operation precisely so that DDL cannot travel
// through EXEC -- a client holding EXEC would otherwise be able to reshape any
// table in the database, and every reshape would go unrecorded.


import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"sync"
	"time"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgconn"
	"github.com/jackc/pgx/v5/pgxpool"
)

const (
	// EventSQL is the kind this stage listens on: 4096 + 28*256 + 2.
	EventSQL uint32 = 11266
	// StageSQL is its stage id.
	StageSQL uint32 = 2
)

// Operations, matching store_wire.go's opStore* block. Numbered, not named, on
// the wire -- so the order here is the contract.
// iota, and the client's copy of this block was missing it -- which made all
// seven of its constants 1 and every operation it sent an EXEC. The compiler
// caught it here, in a switch with seven identical cases, only because this
// stage finally reads them.
const (
	opExec uint32 = iota + 1
	opQuery
	opBegin
	opCommit
	opRollback
	opMigrate
	opCurrentVersion
)

// Value types, matching store_wire.go's wire* block.
const (
	valNull uint8 = iota
	valText
	valInt
	valFloat
	valBool
	valTextArray
	valBytes
)

// Statuses, matching store_wire.go's StoreStatus* block.
//
// THREE VALUES, NOT FIVE, and the gap at 1 and 2 is deliberate: those belong to
// aimee's own operation results, which are a different contract with a different
// owner. The numbers coincide today and the comment in store_wire.go explains at
// length why nothing may rely on that.
const (
	statusOK            uint32 = 0
	statusLimitExceeded uint32 = 3
	statusFailed        uint32 = 4
)

// Limits. The client checks these too, as a fast local failure with a better
// message -- but a limit the sender checks is a convention. These are the
// enforcement, because this module has to hold against a client that is buggy,
// old, or not aimee at all.
const (
	maxStatementBytes = 1 << 20
	maxArgs           = 4096
	maxRowsPerReply   = 4096
	maxCellBytes      = 1 << 20
	maxStatementID    = 64
)

// maxStatementTime is the longest this stage will hold a pooled connection for
// one statement, whatever the caller's deadline says.
const maxStatementTime = time.Minute

// SQLSTATEs PostgreSQL itself answers for a transaction that is not usable.
// Reported rather than invented, so the client's ErrTxClosed path keys on the
// real codes.
const (
	sqlStateNoActiveTransaction = "25P01"
	sqlStateUnableToConnect     = "08001"
)

// txRegistry holds open transactions between calls.
//
// A transaction is a conversation across several bus round trips, so the
// connection has to outlive the call that began it. That is the whole reason
// this stage is stateful, and the reason the state is bounded and reaped:
// a caller that begins a transaction and dies would otherwise hold a pooled
// connection until the process ends.
type txRegistry struct {
	mu      sync.Mutex
	next    uint64
	initErr error
	open    map[uint64]*openTx
	maxOpen int
	ttl     time.Duration
}

type openTx struct {
	mu       sync.Mutex
	tx       pgx.Tx
	conn     *pgxpool.Conn
	lastUsed time.Time
}

// The ceiling and the idle timeout.
//
// maxOpenTx is below any sane pool size on purpose: reaching it means callers
// are leaking transactions, and refusing the next BEGIN says so while the pool
// still has connections for everything else. Exhausting the pool instead would
// present as the whole store hanging.
const (
	maxOpenTx = 64
	txIdleTTL = 5 * time.Minute
)

func newTxRegistry() *txRegistry { return newTxRegistryWithEntropy(rand.Reader) }

// A restarted provider must not deterministically reuse an old client's handle.
// Keep the existing u64 wire: seed each registry from cryptographic entropy,
// then allocate monotonically without wrapping. No entropy means no new lease.
func newTxRegistryWithEntropy(entropy io.Reader) *txRegistry {
	r := &txRegistry{open: map[uint64]*openTx{}, maxOpen: maxOpenTx, ttl: txIdleTTL}
	var seed [8]byte
	if _, err := io.ReadFull(entropy, seed[:]); err != nil {
		r.initErr = fmt.Errorf("transaction handle entropy unavailable: %w", err)
		return r
	}
	r.next = binary.LittleEndian.Uint64(seed[:])
	return r
}

// add registers a live transaction, reaping idle ones first.
func (r *txRegistry) add(tx pgx.Tx, conn *pgxpool.Conn) (uint64, error) {
	r.mu.Lock()
	if r.initErr != nil {
		err := r.initErr
		r.mu.Unlock()
		return 0, err
	}
	if r.next == ^uint64(0) {
		r.mu.Unlock()
		return 0, fmt.Errorf("transaction handle space exhausted")
	}
	expired := r.detachExpiredLocked()
	if len(r.open) >= r.maxOpen {
		r.mu.Unlock()
		rollbackExpired(expired)
		return 0, fmt.Errorf("the store holds %d open transactions, its ceiling; "+
			"a caller is beginning transactions it never ends", r.maxOpen)
	}
	r.next++
	id := r.next
	r.open[id] = &openTx{tx: tx, conn: conn, lastUsed: time.Now()}
	r.mu.Unlock()
	rollbackExpired(expired)
	return id, nil
}

func (r *txRegistry) get(id uint64) (*openTx, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	t, ok := r.open[id]
	if ok {
		t.lastUsed = time.Now()
	}
	return t, ok
}

func (r *txRegistry) remove(id uint64) (*openTx, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	t, ok := r.open[id]
	if ok {
		delete(r.open, id)
	}
	return t, ok
}

// detachExpiredLocked removes transactions idle past the TTL so rollback I/O
// runs outside r.mu without stalling unrelated transactions.
func (r *txRegistry) detachExpiredLocked() []*openTx {
	if r.ttl <= 0 {
		return nil
	}
	cutoff := time.Now().Add(-r.ttl)
	var expired []*openTx
	for id, t := range r.open {
		if t.lastUsed.After(cutoff) {
			continue
		}
		delete(r.open, id)
		expired = append(expired, t)
	}
	return expired
}

// rollbackExpired rolls back and releases abandoned transactions outside r.mu.
//
// ROLLBACK, never commit. An abandoned transaction's writes were never
// confirmed to anyone, and committing them here would turn a caller's crash
// into a durable change nobody asked for.
func rollbackExpired(expired []*openTx) {
	for _, t := range expired {
		t.mu.Lock()
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		_ = t.tx.Rollback(ctx)
		cancel()
		t.conn.Release()
		t.mu.Unlock()
	}
}

// sqlHandler serves the stage.
//
// The pool is resolved on FIRST USE rather than at construction, and that is
// what lets this stage be advertised unconditionally. The alternative -- open
// the pool at startup and drop the stage when there is no DSN -- makes the
// contract and the runtime disagree exactly when the database is unreachable,
// and a caller then gets CAPABILITY_ABSENT from a module that is plainly
// running. An explained failure is a better thing to hand an operator than
// looking absent.
//
// It also avoids a second exemption in TestAdvertisedStagesMatchTheContractFile.
// That guard already carries one, for roundtable-review, and an exemption list
// is where the wrong repair always sits one line from whoever meets the failure.
type sqlHandler struct {
	txs             *txRegistry
	poolFn          func(context.Context) (*pgxpool.Pool, error)
	migrationPoolFn func(context.Context) (*pgxpool.Pool, error)
}

// NewSQLHandler builds the stage's bus handler against the module's pool.
func NewSQLHandler() ring.ModuleHandler {
	return (&sqlHandler{txs: newTxRegistry(), poolFn: SQLPool,
		migrationPoolFn: MigrationPool}).handle
}

// invocationContext bridges an atomic bus cancellation predicate into a
// timeout context without importing module-runtime/busclient so standalone
// exported postgres repositories stay self-contained.
func invocationContext(parent context.Context, timeout time.Duration, cancelled func() bool) (context.Context, func()) {
	ctx, cancel := context.WithTimeout(parent, timeout)
	if cancelled == nil {
		return ctx, cancel
	}
	if cancelled() {
		cancel()
		return ctx, cancel
	}
	var (
		mu      sync.Mutex
		stopped bool
		timer   *time.Timer
	)
	var poll func()
	poll = func() {
		mu.Lock()
		defer mu.Unlock()
		if stopped || ctx.Err() != nil {
			return
		}
		if cancelled() {
			cancel()
			return
		}
		timer.Reset(25 * time.Millisecond)
	}
	mu.Lock()
	timer = time.AfterFunc(25*time.Millisecond, poll)
	mu.Unlock()
	return ctx, func() {
		mu.Lock()
		stopped = true
		timer.Stop()
		mu.Unlock()
		cancel()
	}
}

func (h *sqlHandler) handle(invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	return h.handleContext(context.Background(), invocation, frame)
}

func (h *sqlHandler) handleContext(parent context.Context, invocation ring.ModuleInvocation, frame []byte) ([]byte, ring.ModuleStatus) {
	if invocation.StageID != StageSQL {
		return nil, ring.ModuleStatusInvalidRequest
	}
	r := &reader{buf: frame}
	op, err := r.u32()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	poolFn := h.poolFn
	if op == opMigrate || op == opCurrentVersion {
		poolFn = h.migrationPoolFn
	}
	pool, err := poolFn(parent)
	if err != nil || pool == nil {
		// No database. Refused IN BAND with the reason rather than at the
		// transport, because a caller that can read "AIMEE_STORE_URL is unset"
		// can act on it, where a bare transport failure says only that something
		// went wrong somewhere. SQLSTATE 08001, as the session stage uses for the
		// same condition: a connection failure, so a caller that is starting
		// beside this module waits for it instead of reading a verdict. The
		// stage registers before its database is reachable, and credentials can
		// arrive after the first request.
		return refuse(statusFailed, sqlStateUnableToConnect,
			fmt.Sprintf("the SQL stage has no database: %v", err)), ring.ModuleStatusOK
	}

	// The caller's remaining time bounds the statement, so a query cannot
	// outlive the request that asked for it -- clamped by this stage's own
	// ceiling, because how long a pooled connection may be held is this
	// module's decision and not the caller's.
	//
	// Remaining() rather than reading DeadlineNS directly, which was the first
	// version and was wrong in a way that would not have shown: DeadlineNS is an
	// ABSOLUTE CLOCK_MONOTONIC timestamp, not a duration, so converting it to a
	// Duration gives nanoseconds-since-boot -- always larger than the ceiling,
	// so the clamp would have quietly replaced every caller's deadline with the
	// maximum and nothing would have looked wrong.
	deadline := invocation.Remaining(maxStatementTime)
	if deadline <= 0 {
		// Already expired in flight. Refusing costs nothing; running the
		// statement would spend a connection on an answer nobody can receive.
		return refuse(statusFailed, "", "the request's deadline passed before the "+
			"store could run it"), ring.ModuleStatusOK
	}
	ctx, cancel := invocationContext(parent, deadline, invocation.Cancelled)
	defer cancel()

	switch op {
	case opExec, opQuery:
		return h.statement(ctx, pool, op, r)
	case opBegin:
		return h.begin(ctx, pool, r)
	case opCommit, opRollback:
		return h.finish(ctx, op, r)
	case opMigrate:
		return h.migrate(ctx, pool, r)
	case opCurrentVersion:
		return h.currentVersion(ctx, pool, r)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
}

// statement runs one EXEC or QUERY, on the pool or inside a named transaction.
func (h *sqlHandler) statement(ctx context.Context, pool *pgxpool.Pool, op uint32, r *reader) ([]byte, ring.ModuleStatus) {
	statementID, err := r.str()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if len(statementID) > maxStatementID {
		return refuse(statusLimitExceeded, "",
			fmt.Sprintf("statement id of %d bytes exceeds %d",
				len(statementID), maxStatementID)), ring.ModuleStatusOK
	}
	handle, err := r.u64()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	sql, err := r.str()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if len(sql) > maxStatementBytes {
		return refuse(statusLimitExceeded, "",
				fmt.Sprintf("statement of %d bytes exceeds %d", len(sql), maxStatementBytes)),
			ring.ModuleStatusOK
	}
	args, err := r.args()
	if err != nil {
		if errors.Is(err, errTooManyArgs) {
			return refuse(statusLimitExceeded, "", err.Error()), ring.ModuleStatusOK
		}
		return nil, ring.ModuleStatusInvalidRequest
	}

	q, release, status := h.queryer(pool, handle)
	if status != nil {
		return status, ring.ModuleStatusOK
	}
	if release != nil {
		defer release()
	}

	if op == opExec {
		tag, err := q.Exec(ctx, sql, args...)
		if err != nil {
			return failure(err, statementID), ring.ModuleStatusOK
		}
		w := &writer{}
		w.header(statusOK, "", "")
		w.u64(uint64(tag.RowsAffected()))
		return w.buf, ring.ModuleStatusOK
	}

	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return failure(err, statementID), ring.ModuleStatusOK
	}
	body, err := encodeRows(rows)
	if err != nil {
		if errors.Is(err, errResultTooLarge) {
			return refuse(statusLimitExceeded, "", err.Error()), ring.ModuleStatusOK
		}
		return failure(err, statementID), ring.ModuleStatusOK
	}
	return body, ring.ModuleStatusOK
}

// queryer picks the pool or a transaction. A handle naming no live transaction
// is answered with PostgreSQL's own 25P01, which is what makes it
// distinguishable at the client from a statement refused on its merits.
func (h *sqlHandler) queryer(pool *pgxpool.Pool, handle uint64) (interface {
	Exec(context.Context, string, ...any) (pgconn.CommandTag, error)
	Query(context.Context, string, ...any) (pgx.Rows, error)
}, func(), []byte) {
	if handle == 0 {
		return pool, nil, nil
	}
	t, ok := h.txs.get(handle)
	if !ok {
		return nil, nil, refuse(statusFailed, sqlStateNoActiveTransaction,
			fmt.Sprintf("no open transaction %d: it was committed, rolled back, "+
				"or reaped after being idle", handle))
	}
	t.mu.Lock()
	return t.tx, t.mu.Unlock, nil
}

func (h *sqlHandler) begin(ctx context.Context, pool *pgxpool.Pool, r *reader) ([]byte, ring.ModuleStatus) {
	// BEGIN arrives in the statement frame, so the fields are read and ignored
	// rather than assumed absent.
	if _, err := r.str(); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if _, err := r.u64(); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	if _, err := r.str(); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}

	conn, err := pool.Acquire(ctx)
	if err != nil {
		return failure(err, "begin"), ring.ModuleStatusOK
	}
	tx, err := conn.Begin(ctx)
	if err != nil {
		conn.Release()
		return failure(err, "begin"), ring.ModuleStatusOK
	}
	handle, err := h.txs.add(tx, conn)
	if err != nil {
		_ = tx.Rollback(ctx)
		conn.Release()
		return refuse(statusFailed, "", err.Error()), ring.ModuleStatusOK
	}
	w := &writer{}
	w.header(statusOK, "", "")
	w.u64(handle)
	return w.buf, ring.ModuleStatusOK
}

// finish commits or rolls back, and releases the connection either way.
func (h *sqlHandler) finish(ctx context.Context, op uint32, r *reader) ([]byte, ring.ModuleStatus) {
	if _, err := r.str(); err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	handle, err := r.u64()
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	t, ok := h.txs.remove(handle)
	if !ok {
		return refuse(statusFailed, sqlStateNoActiveTransaction,
			fmt.Sprintf("no open transaction %d to finish", handle)), ring.ModuleStatusOK
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	// The connection goes back to the pool whatever the outcome. Leaking it on
	// a failed commit would remove one connection per failure until there were
	// none, and present as the store slowing down rather than as an error.
	defer t.conn.Release()

	if op == opCommit {
		err = t.tx.Commit(ctx)
	} else {
		err = t.tx.Rollback(ctx)
	}
	if err != nil {
		return failure(err, "finish"), ring.ModuleStatusOK
	}
	w := &writer{}
	w.header(statusOK, "", "")
	return w.buf, ring.ModuleStatusOK
}
