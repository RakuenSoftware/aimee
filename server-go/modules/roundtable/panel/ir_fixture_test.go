package panel

import canonical "github.com/RakuenSoftware/aimee/server-go/ir"

// Test assertions inspect the canonical task message rather than a prompt DTO.
func fixtureInputText(input *canonical.Request) string {
	if input == nil {
		return ""
	}
	text := ""
	for _, message := range input.Messages {
		if message.Role != "user" {
			continue
		}
		for _, block := range message.Blocks {
			if block.Type == "text" && block.Text != nil {
				text += *block.Text
			}
		}
	}
	return text
}

func fixtureTask(text string) *canonical.Request { return canonical.TaskRequest("", text) }
