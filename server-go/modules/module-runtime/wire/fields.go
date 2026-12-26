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

// IsLowerHex reports whether value is an exact-length lowercase hex string.
func IsLowerHex(value string, length int) bool {
	if len(value) != length {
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
