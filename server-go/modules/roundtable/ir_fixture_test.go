package roundtable

import canonical "github.com/RakuenSoftware/aimee/server-go/ir"

// Test assertions inspect the canonical task message rather than a prompt DTO.
func fixtureInputText(input *canonical.Request) string {
	return input.UserInputText()
}
