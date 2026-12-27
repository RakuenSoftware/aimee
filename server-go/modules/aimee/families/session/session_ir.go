package session

import (
	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

func validSessionIREvent(encoded []byte) bool { return canonical.ValidSessionEvent(encoded) }
func decodeIR(encoded []byte, out any) bool   { return canonical.Decode(encoded, out) }
