//go:build windows

package supervisor

import (
	"context"
	"errors"
)

func runChild(context.Context, string, string, map[string]string) error {
	return errors.New("local module compositions require a Unix host")
}
