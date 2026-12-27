package peerwire

import (
	"encoding/binary"
	"errors"
	"math"
	"strconv"
	"strings"
	"time"

	aimeeclient "github.com/RakuenSoftware/aimee/server-go/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/peer"
)

// The aimee module speaks db1-fields-v2, the same counted-fields wire db1 uses,
// rather than a frame of its own:
//
//	Request:  op(u32) | field_count(u32) | (len(u32) | bytes) * field_count
//	Response: status(u32) | field_count(u32) | (len(u32) | bytes) * field_count
//
// Lengths are little-endian and every value travels as text, so there is one
// representation per scalar and neither side negotiates widths or endianness.
// A list reply carries no row count: the module emits rowWidth*N cells and the
// caller divides, refusing a remainder rather than accepting a short final row.
//
// Reusing this wire is deliberate. An earlier draft of this file invented a
// bespoke length-prefixed frame because every OTHER module wire in the tree is
// fixed-size (routing 12 bytes, workspace 140) and none of them could carry an
// 8KB message body. That was the wrong conclusion: the fixed sizes are those
// modules' choices, not a limit of the transport — ModuleCaller fragments and
// reassembles in both directions, bounded only by ring.ModuleMessageMaxBody
// (16MiB). A second dialect would have bought nothing and cost every future
// reader an extra thing to learn.
const (
	// FieldsMax bounds a decoded frame so a corrupt count cannot make either
	// side allocate without limit before the count is checked.
	FieldsMax = 1 << 16
	// MessageWidth is the number of cells one peer message occupies. New cells
	// APPEND, so a reader built against an older width never has its existing
	// field numbering shift underneath it.
	MessageWidth = 11
	// DeliveryWidth is one channel fan-out outcome: session, status, message id.
	// Fixed width for the same reason MessageWidth is -- a list reply carries no
	// row count and the caller divides.
	DeliveryWidth = 3
)

var (
	// ErrWire is a malformed frame: bad counts, truncated cells, or trailing
	// bytes the frame did not declare.
	ErrWire = errors.New("aimee: malformed frame")
	// ErrNulInField is a field containing NUL. Values cross into C readers that
	// treat them as NUL-terminated, where an embedded NUL truncates silently.
	ErrNulInField = errors.New("aimee: field contains NUL")
	// ErrUnrepresentable is a value the frame's own fields cannot express: a
	// cell longer, or a cell count larger, than the u32 that carries it.
	//
	// The encoder REFUSES rather than converting, because the conversion does
	// not fail -- it wraps. A cell of 2^32+8 bytes writes the length 8, then
	// appends all 2^32+8 bytes, and the decoder reads eight of them as the cell
	// and the NEXT FOUR AS A LENGTH PREFIX. That is not truncation, it is frame
	// desynchronisation, and it turns cell CONTENT into framing: everything
	// after the wrap is structure the sender chose.
	//
	// Nothing can reach this today -- every cell that crosses is bounded well
	// below it -- and it is checked anyway, because "unreachable" is a property
	// of the current callers and the encoder is the thing that outlives them.
	ErrUnrepresentable = errors.New("aimee: value too large for its frame field")
	// ErrRowCount is a list reply whose cell count is not a whole number of rows.
	ErrRowCount = errors.New("aimee: reply is not a whole number of rows")
)

// Stage identifiers. Event kinds are DERIVED from the principal ref rather than
// written by hand: the bus formula is 4096 + principal_ref*256 + stage, so a
// module's identity and the kinds it answers on are one fact. Deriving them
// here means the two cannot drift.
//
// 20..23, not 1..4. The store owns stages 1..19 of this principal, and the two
// stage tables meet in one module after the absorption: a peer stage numbered 1
// would advertise the same kind as the store's `state` family, and the loser is
// silently unreachable rather than refused. Peer messaging starts above the
// store's range so the two can grow without meeting again.
const (
	StageDelivery uint32 = 20
	StageInbox    uint32 = 21
	StageGrant    uint32 = 22
	StageChannel  uint32 = 23
)

// EventKind returns the bus event kind for a stage under a principal ref.
//
// The ref is a PARAMETER rather than a constant here. A module has exactly one
// principal, and after the db1 absorption that ref belongs to the store rather
// than to peer messaging -- so the wire must not carry its own copy to disagree
// with. Kinds stay derived, which is what keeps identity and advertisement from
// drifting apart.
func EventKind(ref, stage uint32) uint32 { return 4096 + ref*256 + stage }

// Kinds are derived from the ref at the call site rather than held as package
// vars, since the ref is not this package's to know.
// Operations, numbered within their stage.
const (
	// StageDelivery
	OpSend       uint32 = 1
	OpReply      uint32 = 2
	OpCancelWait uint32 = 3

	// StageInbox
	OpInboxLen  uint32 = 1
	OpInboxPeek uint32 = 2
	OpInboxTake uint32 = 3

	// StageGrant
	OpGrant       uint32 = 1
	OpRevoke      uint32 = 2
	OpGrantExists uint32 = 3

	// StageChannel
	OpChannelJoin    uint32 = 1
	OpChannelLeave   uint32 = 2
	OpChannelSend    uint32 = 3
	OpChannelMembers uint32 = 4
)

// ---- framing -------------------------------------------------------------

// u32 narrows a length or count to the field that carries it, refusing anything
// the field cannot hold.
//
// Split out as a function so the refusal is testable: proving it by encoding a
// four-gigabyte cell would need a four-gigabyte cell, which is why this kind of
// check normally goes untested and therefore unwritten.
func u32(n int) (uint32, error) {
	if n < 0 || uint64(n) > math.MaxUint32 {
		return 0, ErrUnrepresentable
	}
	return uint32(n), nil
}

func appendCells(frame []byte, cells []string) ([]byte, error) {
	var scratch [4]byte
	for _, c := range cells {
		if strings.ContainsRune(c, 0) {
			return nil, ErrNulInField
		}
		n, err := u32(len(c))
		if err != nil {
			return nil, err
		}
		binary.LittleEndian.PutUint32(scratch[:], n)
		frame = append(frame, scratch[:]...)
		frame = append(frame, c...)
	}
	return frame, nil
}

func decodeCells(body []byte) (uint32, []string, error) {
	head, cells, err := aimeeclient.DecodeFields(body)
	if err != nil {
		return 0, nil, ErrWire
	}
	return head, cells, nil
}

// EncodeRequest builds a request frame for one operation.
func EncodeRequest(op uint32, cells []string) ([]byte, error) {
	count, err := u32(len(cells))
	if err != nil {
		return nil, err
	}
	frame := make([]byte, 8, 8+16*len(cells))
	binary.LittleEndian.PutUint32(frame[0:], op)
	binary.LittleEndian.PutUint32(frame[4:], count)
	return appendCells(frame, cells)
}

// DecodeRequest splits a request frame into its operation and cells.
func DecodeRequest(body []byte) (uint32, []string, error) { return decodeCells(body) }

// EncodeResponse builds a response frame carrying a domain status.
func EncodeResponse(status Status, cells []string) ([]byte, error) {
	frame := make([]byte, 8, 8+16*len(cells))
	count, err := u32(len(cells))
	if err != nil {
		return nil, err
	}
	binary.LittleEndian.PutUint32(frame[0:], uint32(status))
	binary.LittleEndian.PutUint32(frame[4:], count)
	return appendCells(frame, cells)
}

// DecodeResponse splits a response frame into its status and cells.
func DecodeResponse(body []byte) (Status, []string, error) {
	head, cells, err := decodeCells(body)
	return Status(head), cells, err
}

// DecodeReply decodes a fields-v2 reply WITHOUT typing its status word.
//
// For replies from another module, whose status enum is its own. db1's status 1
// is MISSING and 4 is FAILED; this package's 1 is no_peer and 4 is hop_limit.
// The integers collide and the meanings do not, so handing a db1 reply to
// DecodeResponse would produce a peerwire.Status that reads as a sensible value
// and means something else entirely -- a wrong answer with no wrong-looking
// step in it.
//
// Returning the raw u32 forces the caller to name which enum it is reading.
func DecodeReply(body []byte) (uint32, []string, error) { return decodeCells(body) }

// ---- scalars as text -----------------------------------------------------

// Itoa renders an integer as the decimal text the wire carries.
func Itoa(v int) string { return aimeeclient.Itoa(v) }

// Btoa renders a bool as the wire's "1"/"0".
func Btoa(v bool) string {
	if v {
		return "1"
	}
	return "0"
}

// Atoi parses a decimal text cell, treating empty as zero.
func Atoi(s string) (int, error) { return aimeeclient.Atoi(s) }

// Atob parses a wire bool, refusing anything that is not one.
//
// It used to answer plain `false` for an unrecognised cell, which made "false"
// and "that was not a bool" the same answer -- while its sibling Atoi returned
// an error that the capability turned into bad_request. The same frame had a
// validated integer cell and an unvalidated boolean one.
//
// The empty string is a legitimate false: the encoder writes "0", but a caller
// that omits an optional flag is saying no rather than saying nonsense.
func Atob(s string) (bool, error) {
	switch s {
	case "1", "true":
		return true, nil
	case "0", "false", "":
		return false, nil
	default:
		return false, ErrWire
	}
}

func timeToText(t time.Time) string {
	if t.IsZero() {
		return ""
	}
	return strconv.FormatInt(t.UnixNano(), 10)
}

// textToTime parses a wire timestamp, refusing a cell that is not one.
//
// The empty string IS a zero time -- that is what timeToText writes for one --
// so those two agree. What must not agree is a CORRUPT cell and an unset one:
// this used to map an unparseable timestamp to the zero time as well, so a
// damaged SentAt arrived as "this message has no send time" and every message
// row decoded successfully no matter what was in that cell.
func textToTime(s string) (time.Time, error) {
	if s == "" {
		return time.Time{}, nil
	}
	ns, err := strconv.ParseInt(s, 10, 64)
	if err != nil {
		return time.Time{}, ErrWire
	}
	return time.Unix(0, ns).UTC(), nil
}

// ---- message rows --------------------------------------------------------

// MessageCells renders one peer message as its fixed-width row.
func MessageCells(m peer.Message) []string {
	return []string{
		m.ID,
		m.CorrelationID,
		m.ConversationID,
		m.FromSession,
		m.FromOwner,
		m.FromLabel,
		m.OriginSession,
		Itoa(m.Hop),
		Btoa(m.IsReply),
		timeToText(m.SentAt),
		m.Text,
	}
}

// DeliveryCells renders one channel fan-out outcome as its fixed-width row.
// The message id is empty on a refusal; the status names why.
func DeliveryCells(d peer.Delivery) []string {
	id := ""
	if d.Err == nil {
		id = d.Message.ID
	}
	return []string{d.Session, Itoa(int(StatusFor(d.Err))), id}
}

// DeliveryRows divides a fan-out reply into outcomes, refusing a remainder.
func DeliveryRows(cells []string) ([]peer.Delivery, error) {
	if len(cells)%DeliveryWidth != 0 {
		return nil, ErrRowCount
	}
	out := make([]peer.Delivery, 0, len(cells)/DeliveryWidth)
	for i := 0; i < len(cells); i += DeliveryWidth {
		code, err := Atoi(cells[i+1])
		if err != nil {
			return nil, ErrWire
		}
		d := peer.Delivery{Session: cells[i]}
		if Status(code) == StatusOK {
			d.Message = peer.Message{ID: cells[i+2]}
		} else {
			d.Err = errors.New("peer: " + Status(code).String())
		}
		out = append(out, d)
	}
	return out, nil
}

// TakeReply splits an OpInboxTake reply into the remaining count and the
// messages drained. The leading cell is the remainder, so a caller can tell a
// complete drain from a capped one without a second call.
func TakeReply(cells []string) (int, []peer.Message, error) {
	if len(cells) == 0 {
		return 0, nil, ErrWire
	}
	remaining, err := Atoi(cells[0])
	if err != nil {
		return 0, nil, ErrWire
	}
	msgs, err := MessageRows(cells[1:])
	if err != nil {
		return 0, nil, err
	}
	return remaining, msgs, nil
}

// MessageRows divides a list reply into messages, refusing a remainder rather
// than returning a short final row.
func MessageRows(cells []string) ([]peer.Message, error) {
	if len(cells)%MessageWidth != 0 {
		return nil, ErrRowCount
	}
	out := make([]peer.Message, 0, len(cells)/MessageWidth)
	for i := 0; i < len(cells); i += MessageWidth {
		row := cells[i : i+MessageWidth]
		hop, err := Atoi(row[7])
		if err != nil {
			return nil, ErrWire
		}
		isReply, err := Atob(row[8])
		if err != nil {
			return nil, ErrWire
		}
		sentAt, err := textToTime(row[9])
		if err != nil {
			return nil, ErrWire
		}
		out = append(out, peer.Message{
			ID:             row[0],
			CorrelationID:  row[1],
			ConversationID: row[2],
			FromSession:    row[3],
			FromOwner:      row[4],
			FromLabel:      row[5],
			OriginSession:  row[6],
			Hop:            hop,
			IsReply:        isReply,
			SentAt:         sentAt,
			Text:           row[10],
		})
	}
	return out, nil
}
