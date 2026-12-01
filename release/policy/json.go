package releasepolicy

import (
	"bytes"
	"encoding/json/jsontext"
	json "encoding/json/v2"
	"io"
	"reflect"
)

// Every exported field in these policy records is required. Check the exact
// shape first, including fields whose zero value is permitted by the contract.
func decodeStrict(data []byte, dst any, maxDepth int) bool {
	d := jsontext.NewDecoder(bytes.NewReader(data))
	return readShape(d, reflect.TypeOf(dst).Elem(), maxDepth) &&
		atEOF(d) && json.Unmarshal(data, dst) == nil
}

func atEOF(d *jsontext.Decoder) bool {
	_, err := d.ReadToken()
	return err == io.EOF
}

func readShape(d *jsontext.Decoder, typ reflect.Type, maxDepth int) bool {
	token, err := d.ReadToken()
	if err != nil || token.Kind() == 'n' || d.StackDepth() > maxDepth {
		return false
	}
	switch typ.Kind() {
	case reflect.Struct, reflect.Map:
		if token.Kind() != '{' {
			return false
		}
		fields := 0
		seen := make(map[string]struct{})
		for d.PeekKind() == '"' {
			key, err := d.ReadToken()
			if err != nil {
				return false
			}
			if _, duplicate := seen[key.String()]; duplicate {
				return false
			}
			seen[key.String()] = struct{}{}
			var fieldType reflect.Type
			if typ.Kind() == reflect.Map {
				fieldType = typ.Elem()
			} else {
				for i := 0; i < typ.NumField(); i++ {
					field := typ.Field(i)
					if field.Tag.Get("json") == key.String() {
						fieldType = field.Type
						break
					}
				}
			}
			if fieldType == nil || !readShape(d, fieldType, maxDepth) {
				return false
			}
			fields++
		}
		if typ.Kind() == reflect.Struct && fields != typ.NumField() {
			return false
		}
		close, err := d.ReadToken()
		return err == nil && close.Kind() == '}'
	case reflect.Slice:
		if token.Kind() != '[' {
			return false
		}
		for d.PeekKind() != ']' {
			if !readShape(d, typ.Elem(), maxDepth) {
				return false
			}
		}
		_, err := d.ReadToken()
		return err == nil
	case reflect.String:
		return token.Kind() == '"'
	case reflect.Int, reflect.Int64:
		return token.Kind() == '0'
	default:
		return false
	}
}
