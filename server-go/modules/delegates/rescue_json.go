package delegates

import (
	"bytes"
	"encoding/json"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/ir"
	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
)

// Ordered native-entry JSON values retain exact decimals. Keys and values never
// pass through a map/double roundtrip before canonical tool-call admission.

type jsonKind byte

const (
	jsonObject jsonKind = iota
	jsonArray
	jsonString
	jsonNumber
	jsonBool
	jsonNull
)

type jsonValue struct {
	kind         jsonKind
	str          string
	num          float64
	numberLexeme string
	boolean      bool
	keys         []string
	vals         []*jsonValue
	items        []*jsonValue
}

func (v *jsonValue) isObject() bool { return v != nil && v.kind == jsonObject }
func (v *jsonValue) isString() bool { return v != nil && v.kind == jsonString }

// get looks up a key case-sensitively, mirroring
// cJSON_GetObjectItemCaseSensitive.
func (v *jsonValue) get(key string) *jsonValue {
	if !v.isObject() {
		return nil
	}
	for i, k := range v.keys {
		if k == key {
			return v.vals[i]
		}
	}
	return nil
}

// Prose scanning may select a complete leading JSON value. The selected value
// itself uses the strict shared lexical contract before any dialect lookup.
func parseJSONPrefix(source string) (*jsonValue, bool) {
	decoder := json.NewDecoder(strings.NewReader(source))
	var raw json.RawMessage
	if decoder.Decode(&raw) != nil || !ir.ValidJSON(raw) {
		return nil, false
	}
	decoder = json.NewDecoder(bytes.NewReader(raw))
	decoder.UseNumber()
	token, err := decoder.Token()
	if err != nil {
		return nil, false
	}
	return parseJSONToken(decoder, token, 0)
}
func parseJSONToken(decoder *json.Decoder, token json.Token, depth int) (*jsonValue, bool) {
	if depth > 512 {
		return nil, false
	}
	switch value := token.(type) {
	case json.Delim:
		if value == '{' {
			node := &jsonValue{kind: jsonObject}
			for decoder.More() {
				key, err := decoder.Token()
				if err != nil {
					return nil, false
				}
				text, ok := key.(string)
				if !ok {
					return nil, false
				}
				token, err := decoder.Token()
				if err != nil {
					return nil, false
				}
				child, ok := parseJSONToken(decoder, token, depth+1)
				if !ok {
					return nil, false
				}
				node.keys = append(node.keys, text)
				node.vals = append(node.vals, child)
			}
			token, err := decoder.Token()
			return node, err == nil && token == json.Delim('}')
		}
		if value == '[' {
			node := &jsonValue{kind: jsonArray}
			for decoder.More() {
				token, err := decoder.Token()
				if err != nil {
					return nil, false
				}
				child, ok := parseJSONToken(decoder, token, depth+1)
				if !ok {
					return nil, false
				}
				node.items = append(node.items, child)
			}
			token, err := decoder.Token()
			return node, err == nil && token == json.Delim(']')
		}
	case string:
		return &jsonValue{kind: jsonString, str: value}, true
	case json.Number:
		number, _ := value.Float64()
		return &jsonValue{kind: jsonNumber, num: number, numberLexeme: string(value)}, true
	case bool:
		return &jsonValue{kind: jsonBool, boolean: value}, true
	case nil:
		return &jsonValue{kind: jsonNull}, true
	}
	return nil, false
}

// printJSON renders compactly, exactly as cJSON_PrintUnformatted does.
func printJSON(v *jsonValue) string {
	var b strings.Builder
	writeJSON(&b, v)
	return b.String()
}

func writeJSON(b *strings.Builder, v *jsonValue) {
	if v == nil {
		b.WriteString("null")
		return
	}
	switch v.kind {
	case jsonNull:
		b.WriteString("null")
	case jsonBool:
		if v.boolean {
			b.WriteString("true")
		} else {
			b.WriteString("false")
		}
	case jsonNumber:
		if v.numberLexeme != "" {
			b.WriteString(v.numberLexeme)
		} else {
			b.WriteString(jsonx.FormatCJSONNumber(v.num))
		}
	case jsonString:
		writeJSONString(b, v.str)
	case jsonArray:
		b.WriteByte('[')
		for i, item := range v.items {
			if i > 0 {
				b.WriteByte(',')
			}
			writeJSON(b, item)
		}
		b.WriteByte(']')
	case jsonObject:
		b.WriteByte('{')
		for i, k := range v.keys {
			if i > 0 {
				b.WriteByte(',')
			}
			writeJSONString(b, k)
			b.WriteByte(':')
			writeJSON(b, v.vals[i])
		}
		b.WriteByte('}')
	}
}

func clampToInt(d float64) int {
	return int(jsonx.ClampCJSONInt(d))
}

func writeJSONString(b *strings.Builder, s string) {
	jsonx.WriteCJSONString(b, s)
}

// orderedObject builds an arguments object in insertion order.
type orderedObject struct {
	keys []string
	vals []*jsonValue
}

func (o *orderedObject) addParameterValue(key, value string) {
	if key == "" {
		return
	}
	// A parameter that is itself JSON keeps its type; anything else is a
	// string. A model writing command=ls must not have "ls" parsed away.
	if parsed, ok := parseJSONPrefix(value); ok && ir.ValidJSON([]byte(trimC(value))) {
		o.keys = append(o.keys, key)
		o.vals = append(o.vals, parsed)
		return
	}
	o.keys = append(o.keys, key)
	o.vals = append(o.vals, &jsonValue{kind: jsonString, str: value})
}

func (o *orderedObject) print() string {
	return printJSON(&jsonValue{kind: jsonObject, keys: o.keys, vals: o.vals})
}
