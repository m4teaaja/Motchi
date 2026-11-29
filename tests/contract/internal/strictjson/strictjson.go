// Package strictjson is the test-only strict JSON reader used by the contract tests. It enforces the
// repository JSON rules (REPOSITORY_STRUCTURE.md): bounded size and depth, strict UTF-8 without BOM, no
// duplicate names, exactly one value, and closed objects checked by the per-contract validators.
package strictjson

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"regexp"
	"unicode/utf8"
)

// Error carries a stable rule name (the suffix of invalid fixture names) and a detail.
type Error struct {
	Rule   string
	Detail string
}

func (e *Error) Error() string { return e.Rule + ": " + e.Detail }

// Fail builds an Error.
func Fail(rule, format string, a ...any) error { return &Error{rule, fmt.Sprintf(format, a...)} }

// Rule returns the rule name of err, or "" if err is not an *Error.
func Rule(err error) string {
	var e *Error
	if errors.As(err, &e) {
		return e.Rule
	}
	return ""
}

// Parse decodes raw into a generic tree (map[string]any, []any, json.Number, string, bool, nil).
func Parse(raw []byte, maxBytes, maxDepth int) (any, error) {
	if len(raw) > maxBytes {
		return nil, Fail("too_large", "%d bytes exceeds %d", len(raw), maxBytes)
	}
	if bytes.HasPrefix(raw, []byte{0xEF, 0xBB, 0xBF}) {
		return nil, Fail("bom", "byte order mark")
	}
	if !utf8.Valid(raw) {
		return nil, Fail("invalid_utf8", "not UTF-8")
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	v, err := value(dec, 0, maxDepth)
	if err != nil {
		return nil, err
	}
	if _, err := dec.Token(); err != io.EOF {
		return nil, Fail("trailing_data", "content after the top-level value")
	}
	return v, nil
}

func value(dec *json.Decoder, depth, maxDepth int) (any, error) {
	tok, err := dec.Token()
	if err != nil {
		return nil, Fail("syntax", "%v", err)
	}
	switch t := tok.(type) {
	case json.Delim:
		if depth+1 > maxDepth {
			return nil, Fail("too_deep", "nesting above %d", maxDepth)
		}
		switch t {
		case '{':
			m := map[string]any{}
			for dec.More() {
				kt, err := dec.Token()
				if err != nil {
					return nil, Fail("syntax", "%v", err)
				}
				k, ok := kt.(string)
				if !ok {
					return nil, Fail("syntax", "object key")
				}
				if _, dup := m[k]; dup {
					return nil, Fail("duplicate_key", "%q", k)
				}
				v, err := value(dec, depth+1, maxDepth)
				if err != nil {
					return nil, err
				}
				m[k] = v
			}
			if _, err := dec.Token(); err != nil {
				return nil, Fail("syntax", "%v", err)
			}
			return m, nil
		case '[':
			var a []any
			for dec.More() {
				v, err := value(dec, depth+1, maxDepth)
				if err != nil {
					return nil, err
				}
				a = append(a, v)
			}
			if _, err := dec.Token(); err != nil {
				return nil, Fail("syntax", "%v", err)
			}
			if a == nil {
				a = []any{}
			}
			return a, nil
		}
		return nil, Fail("syntax", "unexpected %v", t)
	default:
		return tok, nil
	}
}

// Object checks that v is an object with exactly the required keys plus any of the optional keys.
func Object(v any, where string, required []string, optional ...string) (map[string]any, error) {
	m, ok := v.(map[string]any)
	if !ok {
		return nil, Fail("wrong_type", "%s is not an object", where)
	}
	allowed := map[string]bool{}
	for _, k := range required {
		allowed[k] = true
		if _, ok := m[k]; !ok {
			return nil, Fail("missing_field", "%s.%s", where, k)
		}
	}
	for _, k := range optional {
		allowed[k] = true
	}
	for k := range m {
		if !allowed[k] {
			return nil, Fail("unknown_field", "%s.%s", where, k)
		}
	}
	return m, nil
}

// String returns v as a string matching re (if non-nil) with at most maxLen bytes.
func String(v any, where string, re *regexp.Regexp, maxLen int) (string, error) {
	s, ok := v.(string)
	if !ok {
		return "", Fail("wrong_type", "%s is not a string", where)
	}
	if len(s) > maxLen || (re != nil && !re.MatchString(s)) {
		return "", Fail("invalid_value", "%s", where)
	}
	return s, nil
}

// Enum returns v as a string from allowed.
func Enum(v any, where string, allowed []string) (string, error) {
	s, ok := v.(string)
	if !ok {
		return "", Fail("wrong_type", "%s is not a string", where)
	}
	for _, a := range allowed {
		if s == a {
			return s, nil
		}
	}
	return "", Fail("invalid_value", "%s=%q", where, s)
}

var intRE = regexp.MustCompile(`^(0|-?[1-9][0-9]{0,15})$`)

// Int returns v as an integer within [lo, hi]; fractions, exponents and huge values are rejected.
func Int(v any, where string, lo, hi int64) (int64, error) {
	n, ok := v.(json.Number)
	if !ok {
		return 0, Fail("wrong_type", "%s is not a number", where)
	}
	if !intRE.MatchString(n.String()) {
		return 0, Fail("invalid_value", "%s is not an integer", where)
	}
	i, err := n.Int64()
	if err != nil || i < lo || i > hi {
		return 0, Fail("invalid_value", "%s out of range", where)
	}
	return i, nil
}

// Array returns v as an array with between lo and hi elements.
func Array(v any, where string, lo, hi int) ([]any, error) {
	a, ok := v.([]any)
	if !ok {
		return nil, Fail("wrong_type", "%s is not an array", where)
	}
	if len(a) < lo || len(a) > hi {
		return nil, Fail("invalid_value", "%s has %d elements", where, len(a))
	}
	return a, nil
}
