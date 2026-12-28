package economizer

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/ir"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
)

// cJSON-compatible JSON printing.
//
// The fold embeds serialized sub-objects directly into its skeleton text (a
// canonical tool input or a structured tool-result body) and
// hashes serialized messages for the freeze digest. Both of those live inside the
// folded prefix, which must stay byte-identical turn to turn or the prompt cache
// goes cold — the exact failure #2552 fixed.
//
// Go's encoding/json cannot be used for that text, because it differs from cJSON
// in two ways that change bytes without changing meaning:
//
//	cJSON_PrintUnformatted: {"zeta":1,"alpha":"a<b&c","path":"/x/y"}
//	Go json.Marshal(map):   {"alpha":"a<b&c","path":"/x/y","zeta":1}
//
//  1. Go sorts map keys; cJSON preserves insertion order.
//  2. Go HTML-escapes <, > and & by default.
//
// So this file reproduces cJSON's printer: insertion order preserved, cJSON's
// escape set, and the vendored codec's exact parsed decimal tokens. Newly
// constructed numbers retain the legacy numeric formatting below.

// JSONValue is an order-preserving parsed JSON value.
type JSONValue struct {
	Kind         JSONKind
	Str          string
	Num          float64
	numberLexeme string
	numberValue  float64
	Bool         bool
	Keys         []string     // object key order, as parsed
	Vals         []*JSONValue // object values, parallel to Keys
	Items        []*JSONValue // array elements
}

// JSONKind enumerates the value kinds cJSON distinguishes.
type JSONKind int

const (
	JSONNull JSONKind = iota
	JSONFalse
	JSONTrue
	JSONNumber
	JSONString
	JSONArray
	JSONObject
)

// ParseJSON parses raw into an order-preserving tree, or returns nil if raw is
// not valid JSON (mirroring cJSON_ParseWithLength returning NULL).
func ParseJSON(raw string) *JSONValue {
	if !ir.ValidJSONScalarString(raw) {
		return nil
	}
	return parseJSONReader(strings.NewReader(raw))
}

// ParseJSONBytes parses raw bytes into an order-preserving tree without copying
// raw into a string first.
func ParseJSONBytes(raw []byte) *JSONValue {
	if !ir.ValidJSONScalarBytes(raw) {
		return nil
	}
	return parseJSONReader(bytes.NewReader(raw))
}

func parseJSONReader(r io.Reader) *JSONValue {
	dec := json.NewDecoder(r)
	dec.UseNumber()
	tok, err := dec.Token()
	if err != nil {
		return nil
	}
	v, err := parseJSONValue(dec, tok, 0)
	if err != nil {
		return nil
	}
	if _, err := dec.Token(); err != io.EOF {
		return nil
	}
	return v
}

// Native and canonical ingress use the same strict, bounded framing.
func parseJSONValue(dec *json.Decoder, tok json.Token, depth int) (*JSONValue, error) {
	if depth > 512 {
		return nil, fmt.Errorf("JSON nesting exceeds canonical limit")
	}
	switch t := tok.(type) {
	case json.Delim:
		switch t {
		case '{':
			v := &JSONValue{Kind: JSONObject}
			names := make(map[string]bool)
			for {
				kt, err := dec.Token()
				if err != nil {
					return nil, err
				}
				if d, ok := kt.(json.Delim); ok && d == '}' {
					return v, nil
				}
				key, ok := kt.(string)
				if !ok || names[key] || strings.ContainsRune(key, 0) {
					return nil, fmt.Errorf("invalid or duplicate object key")
				}
				names[key] = true
				vt, err := dec.Token()
				if err != nil {
					return nil, err
				}
				child, err := parseJSONValue(dec, vt, depth+1)
				if err != nil {
					return nil, err
				}
				v.Keys = append(v.Keys, key)
				v.Vals = append(v.Vals, child)
			}
		case '[':
			v := &JSONValue{Kind: JSONArray}
			for {
				vt, err := dec.Token()
				if err != nil {
					return nil, err
				}
				if d, ok := vt.(json.Delim); ok && d == ']' {
					return v, nil
				}
				child, err := parseJSONValue(dec, vt, depth+1)
				if err != nil {
					return nil, err
				}
				v.Items = append(v.Items, child)
			}
		}
		return nil, fmt.Errorf("unexpected delimiter %v", t)
	case string:
		if strings.ContainsRune(t, 0) {
			return nil, fmt.Errorf("embedded NUL string")
		}
		return &JSONValue{Kind: JSONString, Str: t}, nil
	case json.Number:
		f, _ := t.Float64() // Range overflow/underflow remains exact in the retained token.
		return &JSONValue{Kind: JSONNumber, Num: f, numberLexeme: string(t), numberValue: f}, nil
	case bool:
		if t {
			return &JSONValue{Kind: JSONTrue, Bool: true}, nil
		}
		return &JSONValue{Kind: JSONFalse}, nil
	case nil:
		return &JSONValue{Kind: JSONNull}, nil
	}
	return nil, fmt.Errorf("unexpected token %v", tok)
}

// CJSONNumber spells a number the way cJSON's print_number does.
func CJSONNumber(d float64) string {
	return jsonx.FormatCJSONNumber(d)
}

func cjsonEscape(b *strings.Builder, s string) {
	jsonx.WriteCJSONString(b, s)
}

// PrintJSONUnformatted renders v the way cJSON_PrintUnformatted does: no
// whitespace, object keys in their original order.
func PrintJSONUnformatted(v *JSONValue) string {
	var b strings.Builder
	printJSON(&b, v)
	return b.String()
}

func printJSON(b *strings.Builder, v *JSONValue) {
	if v == nil {
		b.WriteString("null")
		return
	}
	switch v.Kind {
	case JSONNull:
		b.WriteString("null")
	case JSONFalse:
		b.WriteString("false")
	case JSONTrue:
		b.WriteString("true")
	case JSONNumber:
		b.WriteString(v.numberText())
	case JSONString:
		cjsonEscape(b, v.Str)
	case JSONArray:
		b.WriteByte('[')
		for i, item := range v.Items {
			if i > 0 {
				b.WriteByte(',')
			}
			printJSON(b, item)
		}
		b.WriteByte(']')
	case JSONObject:
		b.WriteByte('{')
		for i, key := range v.Keys {
			if i > 0 {
				b.WriteByte(',')
			}
			cjsonEscape(b, key)
			b.WriteByte(':')
			printJSON(b, v.Vals[i])
		}
		b.WriteByte('}')
	}
}

// Preserve parsed decimal tokens through folding/cloning. Constructed numbers
// retain the existing cJSON spelling; direct numeric mutation invalidates proof.
func (v *JSONValue) numberText() string {
	if v.numberLexeme != "" && math.Float64bits(v.Num) == math.Float64bits(v.numberValue) {
		return v.numberLexeme
	}
	return CJSONNumber(v.Num)
}
