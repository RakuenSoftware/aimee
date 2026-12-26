// Bounded streaming Server-Sent Events (SSE) reader and same-origin endpoint resolver.
package egress

import (
	"bufio"
	"bytes"
	"errors"
	"io"
	"net/url"
	"strings"
)

type sseFrameLimits struct {
	MaxLineBytes       int
	MaxEventBytes      int
	MaxConnectionBytes int64
}

func defaultSSEFrameLimits() sseFrameLimits {
	defaults := DefaultSSELimits()
	return sseFrameLimits{
		MaxLineBytes:       defaults.MaxLineBytes,
		MaxEventBytes:      defaults.MaxEventBytes,
		MaxConnectionBytes: defaults.MaxConnectionBytes,
	}
}

type sseEvent struct {
	Name string
	Data string
}

func readBoundedSSELine(r *bufio.Reader, maxBytes int) ([]byte, error) {
	var line []byte
	for {
		part, err := r.ReadSlice('\n')
		if len(line)+len(part) > maxBytes {
			return nil, errors.New("SSE line byte limit exceeded")
		}
		line = append(line, part...)
		if err == nil {
			return line, nil
		}
		if !errors.Is(err, bufio.ErrBufferFull) {
			return line, err
		}
	}
}

func sameOriginResolve(baseURL, ref string) string {
	base, err := url.Parse(baseURL)
	if err != nil {
		return ""
	}
	parsedRef, err := url.Parse(ref)
	if err != nil {
		return ""
	}
	resolved := base.ResolveReference(parsedRef)
	if resolved.Scheme != base.Scheme || !strings.EqualFold(resolved.Host, base.Host) {
		return ""
	}
	return resolved.String()
}

type sseReader struct {
	br              *bufio.Reader
	limits          sseFrameLimits
	connectionBytes int64
	onBytes         func(int)
}

func newSSEReader(r io.Reader, limits sseFrameLimits, onBytes func(int)) *sseReader {
	def := defaultSSEFrameLimits()
	if limits.MaxLineBytes <= 0 {
		limits.MaxLineBytes = def.MaxLineBytes
	}
	if limits.MaxEventBytes <= 0 {
		limits.MaxEventBytes = def.MaxEventBytes
	}
	if limits.MaxConnectionBytes <= 0 {
		limits.MaxConnectionBytes = def.MaxConnectionBytes
	}
	bufSize := limits.MaxLineBytes
	if bufSize > 64<<10 {
		bufSize = 64 << 10
	}
	return &sseReader{
		br:      bufio.NewReaderSize(r, bufSize),
		limits:  limits,
		onBytes: onBytes,
	}
}

func (r *sseReader) Next() (sseEvent, error) {
	var eventName string
	var data bytes.Buffer

	for {
		lineBytes, err := readBoundedSSELine(r.br, r.limits.MaxLineBytes)
		r.connectionBytes += int64(len(lineBytes))
		if r.connectionBytes > r.limits.MaxConnectionBytes {
			return sseEvent{}, errors.New("SSE connection byte limit exceeded")
		}
		if len(lineBytes) > 0 && r.onBytes != nil {
			r.onBytes(len(lineBytes))
		}
		line := strings.TrimRight(string(lineBytes), "\r\n")
		switch {
		case line == "":
			if data.Len() > 0 {
				return sseEvent{
					Name: eventName,
					Data: strings.TrimRight(data.String(), "\n"),
				}, nil
			}
			eventName = ""
		case strings.HasPrefix(line, ":"):
		case strings.HasPrefix(line, "event:"):
			eventName = strings.TrimSpace(line[len("event:"):])
		case strings.HasPrefix(line, "data:"):
			value := strings.TrimPrefix(line[len("data:"):], " ")
			additional := len(value)
			if data.Len() > 0 {
				additional++
			}
			if data.Len()+additional > r.limits.MaxEventBytes {
				return sseEvent{}, errors.New("SSE event byte limit exceeded")
			}
			if data.Len() > 0 {
				data.WriteByte('\n')
			}
			data.WriteString(value)
		}
		if err != nil {
			return sseEvent{}, err
		}
	}
}
