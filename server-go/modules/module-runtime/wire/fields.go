// Package wire validates fixed-width fields in module event frames.
package wire

// ZeroPadding reports whether every padding byte is zero.
func ZeroPadding(value []byte) bool {
	for _, item := range value {
		if item != 0 {
			return false
		}
	}
	return true
}

// NonzeroText reports whether text contains no NUL byte. Empty fields are allowed.
func NonzeroText(value []byte) bool {
	for _, item := range value {
		if item == 0 {
			return false
		}
	}
	return true
}

// DecodeFixedText validates a length-prefixed NUL-padded field inside slot,
// rejecting lengths past maximum (or len(slot)), embedded NULs, and nonzero
// trailing padding.
func DecodeFixedText(slot []byte, length, maximum uint32) (string, bool) {
	if length > maximum || int(length) > len(slot) {
		return "", false
	}
	n := int(length)
	if !NonzeroText(slot[:n]) || !ZeroPadding(slot[n:]) {
		return "", false
	}
	return string(slot[:n]), true
}

// IsLowerHex reports whether value is an exact-length lowercase hex string.
func IsLowerHex(value string, length int) bool {
	return IsLowerHexRange(value, length, length)
}

// IsLowerHexRange reports whether value is a lowercase hex string whose byte
// length lies within [minLen, maxLen].
func IsLowerHexRange(value string, minLen, maxLen int) bool {
	if len(value) < minLen || len(value) > maxLen {
		return false
	}
	for i := 0; i < len(value); i++ {
		c := value[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}
