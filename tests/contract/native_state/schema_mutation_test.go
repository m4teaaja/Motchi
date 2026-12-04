package native_state

import (
	"encoding/json"
	"fmt"
	"math/big"
	"os"
	"strings"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

type schemaConstraint struct {
	pointer string
	keyword string
	value   any
	index   int
	path    []string
	mapKey  string
}

func TestEverySchemaConstraintMutationChangesCaseOutcome(t *testing.T) {
	schema := schemaFile(t)
	base := loadFixture(t, "valid", "populated.json")
	constraints := collectConstraints(schema, base)
	if len(constraints) == 0 {
		t.Fatal("schema walk found no constraints")
	}
	byPointer := map[string][]schemaConstraint{}
	var pointers []string
	for _, constraint := range constraints {
		if _, exists := byPointer[constraint.pointer]; !exists {
			pointers = append(pointers, constraint.pointer)
		}
		byPointer[constraint.pointer] = append(byPointer[constraint.pointer], constraint)
	}

	var survivors []string
	for _, pointer := range pointers {
		instances := byPointer[pointer]
		constraint := instances[0]
		mutant := cloneSchema(t, schema)
		if err := weakenConstraint(mutant, constraint); err != nil {
			t.Fatalf("weaken %s: %v", constraint.pointer, err)
		}
		changed := false
		for _, instance := range instances {
			for _, witness := range constraintWitnesses(t, base, instance) {
				baselineErr := schemaValidate(schema, witness)
				mutantErr := schemaValidate(mutant, witness)
				if (baselineErr == nil) != (mutantErr == nil) {
					changed = true
					break
				}
			}
			if changed {
				break
			}
		}
		if !changed {
			survivors = append(survivors, pointer)
		}
	}
	if len(survivors) != 0 {
		t.Errorf("schema constraint mutants survived (pointer):\n%s", strings.Join(survivors, "\n"))
	}
}

func TestRoleMetadataLengthLimitsAtBoundary(t *testing.T) {
	schema := schemaFile(t)
	base := loadFixture(t, "valid", "populated.json")
	state := base.(map[string]any)
	accepted := state["accepted"].(map[string]any)["dev"].(map[string]any)
	roles := accepted["roles"].(map[string]any)
	applicability := state["applicability"].(map[string]any)["dev"].(map[string]any)

	limits := map[string]int64{
		"root": 512000, "timestamp": 16384, "snapshot": 2000000,
		"targets": 5000000, "channel": 5000000,
	}
	if len(roles) != 5 {
		t.Fatalf("fixture roles count=%d want 5", len(roles))
	}
	for role, limit := range limits {
		assertLengthBoundary(t, schema, base, []string{"accepted", "dev", "roles", role}, limit)
	}
	if _, ok := applicability["channelRole"]; !ok {
		t.Fatal("fixture lacks channelRole")
	}
	assertLengthBoundary(t, schema, base, []string{"applicability", "dev", "channelRole"}, 5000000)
}

func TestTargetIdentityRequiredNameAndLengthBoundary(t *testing.T) {
	schema := schemaFile(t)
	base := loadFixture(t, "valid", "populated.json")
	targetPaths := [][]string{
		{"accepted", "dev", "target"},
		{"applicability", "dev", "target"},
	}
	for _, path := range targetPaths {
		label := strings.Join(path, ".")
		missingName := cloneValue(t, base)
		target, err := valueAtPath(missingName, path)
		if err != nil {
			t.Fatal(err)
		}
		delete(target.(map[string]any), "name")
		if err := schemaValidate(schema, missingName); err == nil {
			t.Errorf("schema accepted %s without required name", label)
		}

		for _, tc := range []struct {
			length int64
			valid  bool
		}{{134217728, true}, {134217729, false}} {
			probe := cloneValue(t, base)
			value, err := valueAtPath(probe, path)
			if err != nil {
				t.Fatal(err)
			}
			value.(map[string]any)["length"] = json.Number(fmt.Sprint(tc.length))
			err = schemaValidate(schema, probe)
			if (err == nil) != tc.valid {
				t.Errorf("%s length %d valid=%v, error=%v", label, tc.length, tc.valid, err)
			}
		}
	}
}

func assertLengthBoundary(t *testing.T, schema map[string]any, base any, path []string, limit int64) {
	t.Helper()
	if limit == 5000000 && exactInt(schema["$defs"].(map[string]any)["metadataIdentity"].(map[string]any)["properties"].(map[string]any)["length"].(map[string]any)["maximum"]) != limit {
		t.Errorf("schema path %s does not resolve to length maximum %d", strings.Join(path, "."), limit)
	}
	for _, tc := range []struct {
		length int64
		valid  bool
	}{{limit, true}, {limit + 1, false}} {
		probe := cloneValue(t, base)
		at, err := valueAtPath(probe, path)
		if err != nil {
			t.Fatal(err)
		}
		at.(map[string]any)["length"] = json.Number(fmt.Sprint(tc.length))
		err = schemaValidate(schema, probe)
		if (err == nil) != tc.valid {
			t.Errorf("%s length %d valid=%v, error=%v", strings.Join(path, "."), tc.length, tc.valid, err)
		}
	}
}

func collectConstraints(root map[string]any, instance any) []schemaConstraint {
	var out []schemaConstraint
	var walk func(map[string]any, string, any, []string, string)
	walk = func(node map[string]any, ptr string, value any, path []string, mapKey string) {
		add := func(keyword string, value any, index int) {
			out = append(out, schemaConstraint{pointer: ptr + "/" + keyword, keyword: keyword, value: value, index: index, path: append([]string(nil), path...), mapKey: mapKey})
		}
		if ref, ok := node["$ref"].(string); ok {
			name := strings.TrimPrefix(ref, "#/$defs/")
			walk(root["$defs"].(map[string]any)[name].(map[string]any), "#/$defs/"+name, value, path, mapKey)
		}
		if all, ok := node["allOf"].([]any); ok {
			for i, sub := range all {
				walk(sub.(map[string]any), fmt.Sprintf("%s/allOf/%d", ptr, i), value, path, mapKey)
			}
		}
		if req, ok := node["required"].([]any); ok {
			for i, entry := range req {
				out = append(out, schemaConstraint{pointer: fmt.Sprintf("%s/required/%d", ptr, i), keyword: "required", value: entry, index: i, path: append([]string(nil), path...), mapKey: mapKey})
			}
		}
		for _, keyword := range []string{"minimum", "maximum", "maxLength", "maxProperties", "const", "pattern", "type"} {
			if val, ok := node[keyword]; ok {
				add(keyword, val, -1)
			}
		}
		if values, ok := node["enum"].([]any); ok {
			for i, entry := range values {
				add(fmt.Sprintf("enum/%d", i), entry, i)
			}
		}
		if node["additionalProperties"] == false {
			add("additionalProperties", false, -1)
		}
		if properties, ok := node["properties"].(map[string]any); ok {
			if object, ok := value.(map[string]any); ok {
				for key, child := range properties {
					if childSchema, ok := child.(map[string]any); ok {
						if childValue, exists := object[key]; exists {
							walk(childSchema, ptr+"/properties/"+key, childValue, appendPath(path, key), "")
						}
					}
				}
			}
		}
		if propertyNames, ok := node["propertyNames"].(map[string]any); ok {
			if object, ok := value.(map[string]any); ok {
				for key := range object {
					walk(propertyNames, ptr+"/propertyNames", key, path, key)
				}
			}
		}
		if additional, ok := node["additionalProperties"].(map[string]any); ok {
			if object, ok := value.(map[string]any); ok {
				properties, _ := node["properties"].(map[string]any)
				for key, childValue := range object {
					if _, declared := properties[key]; !declared {
						walk(additional, ptr+"/additionalProperties", childValue, appendPath(path, key), "")
					}
				}
			}
		}
	}
	walk(root, "#", instance, nil, "")
	return out
}

func appendPath(path []string, element string) []string {
	out := append([]string(nil), path...)
	return append(out, element)
}

func weakenConstraint(schema map[string]any, constraint schemaConstraint) error {
	switch constraint.keyword {
	case "required":
		return removeSchemaPointer(schema, constraint.pointer)
	case "minimum":
		return setSchemaPointer(schema, constraint.pointer, json.Number(adjacentInteger(constraint.value, -1)))
	case "maximum", "maxLength", "maxProperties":
		return setSchemaPointer(schema, constraint.pointer, json.Number(adjacentInteger(constraint.value, 1)))
	case "const":
		return setSchemaPointer(schema, constraint.pointer, json.Number("2"))
	case "pattern":
		return removeSchemaPointer(schema, constraint.pointer)
	case "type":
		return removeSchemaPointer(schema, constraint.pointer)
	case "additionalProperties":
		return setSchemaPointer(schema, constraint.pointer, true)
	default:
		if strings.HasPrefix(constraint.keyword, "enum/") {
			return appendSchemaPointer(schema, constraint.pointer, fmt.Sprintf("mutation-enum-%d", constraint.index))
		}
		return fmt.Errorf("unsupported constraint keyword %s", constraint.keyword)
	}
}

func constraintWitnesses(t *testing.T, base any, constraint schemaConstraint) []any {
	t.Helper()
	var values []any
	switch constraint.keyword {
	case "required":
		probe := cloneValue(t, base)
		object, err := valueAtPath(probe, constraint.path)
		if err == nil {
			delete(object.(map[string]any), fmt.Sprint(constraint.value))
			values = append(values, probe)
		}
	case "minimum":
		values = append(values, valueProbe(t, base, constraint, json.Number(adjacentInteger(constraint.value, -1))))
	case "maximum":
		values = append(values, valueProbe(t, base, constraint, json.Number(adjacentInteger(constraint.value, 1))))
	case "maxLength":
		values = append(values, valueProbe(t, base, constraint, strings.Repeat("a", int(exactInt(constraint.value)+1))))
	case "maxProperties":
		probe := cloneValue(t, base)
		object, err := valueAtPath(probe, constraint.path)
		if err == nil {
			m := object.(map[string]any)
			m["mutation-probe"] = nil
			values = append(values, probe)
		}
	case "enum/0", "enum/1", "enum/2", "enum/3":
		probe := cloneValue(t, base)
		marker := fmt.Sprintf("mutation-enum-%d", constraint.index)
		if constraint.mapKey != "" {
			object, err := valueAtPath(probe, constraint.path)
			if err == nil {
				m := object.(map[string]any)
				value := m[constraint.mapKey]
				delete(m, constraint.mapKey)
				m[marker] = value
				values = append(values, probe)
			}
		} else {
			values = append(values, valueProbe(t, base, constraint, marker))
		}
	case "const":
		values = append(values, valueProbe(t, base, constraint, json.Number("2")))
	case "pattern":
		for _, candidate := range []string{"!", "", strings.Repeat("A", 64), "0000-01-02T03:04:05Z"} {
			values = append(values, valueProbe(t, base, constraint, candidate))
		}
	case "type":
		switch constraint.value {
		case "object":
			values = append(values, valueProbe(t, base, constraint, "wrong-type"))
		case "string":
			values = append(values, valueProbe(t, base, constraint, map[string]any{}))
		case "integer":
			values = append(values, valueProbe(t, base, constraint, "1"))
		}
	case "additionalProperties":
		probe := cloneValue(t, base)
		object, err := valueAtPath(probe, constraint.path)
		if err == nil {
			object.(map[string]any)["mutation-probe"] = nil
			values = append(values, probe)
		}
	}
	return values
}

func valueProbe(t *testing.T, base any, constraint schemaConstraint, value any) any {
	t.Helper()
	probe := cloneValue(t, base)
	if constraint.mapKey != "" {
		object, err := valueAtPath(probe, constraint.path)
		if err == nil {
			m := object.(map[string]any)
			old := m[constraint.mapKey]
			delete(m, constraint.mapKey)
			m[fmt.Sprint(value)] = old
		}
		return probe
	}
	parentPath := constraint.path
	if len(parentPath) == 0 {
		return value
	}
	parent, err := valueAtPath(probe, parentPath[:len(parentPath)-1])
	if err == nil {
		parent.(map[string]any)[parentPath[len(parentPath)-1]] = value
	}
	return probe
}

func valueAtPath(value any, path []string) (any, error) {
	current := value
	for _, element := range path {
		object, ok := current.(map[string]any)
		if !ok {
			return nil, fmt.Errorf("path %v crosses non-object at %q", path, element)
		}
		next, ok := object[element]
		if !ok {
			return nil, fmt.Errorf("path %v missing %q", path, element)
		}
		current = next
	}
	return current, nil
}

func adjacentInteger(value any, delta int64) string {
	integer := new(big.Int)
	if _, ok := integer.SetString(fmt.Sprint(value), 10); !ok {
		panic(fmt.Sprintf("not an integer: %v", value))
	}
	return integer.Add(integer, big.NewInt(delta)).String()
}

func setSchemaPointer(root map[string]any, pointer string, value any) error {
	parent, key, err := schemaPointerParent(root, pointer)
	if err != nil {
		return err
	}
	switch target := parent.(type) {
	case map[string]any:
		target[key] = value
	case []any:
		index, err := parseIndex(key, len(target))
		if err != nil {
			return err
		}
		target[index] = value
	default:
		return fmt.Errorf("pointer parent %s is %T", pointer, parent)
	}
	return nil
}

func removeSchemaPointer(root map[string]any, pointer string) error {
	parent, key, err := schemaPointerParent(root, pointer)
	if err != nil {
		return err
	}
	switch target := parent.(type) {
	case map[string]any:
		delete(target, key)
	case []any:
		index, err := parseIndex(key, len(target))
		if err != nil {
			return err
		}
		*(&target) = append(target[:index], target[index+1:]...)
		// Store the resized array back through its grandparent pointer.
		if err := setSchemaPointer(root, pointer[:strings.LastIndex(pointer, "/")], target); err != nil {
			return err
		}
	default:
		return fmt.Errorf("pointer parent %s is %T", pointer, parent)
	}
	return nil
}

func schemaPointerParent(root map[string]any, pointer string) (any, string, error) {
	parts := strings.Split(strings.TrimPrefix(pointer, "#/"), "/")
	if len(parts) < 1 {
		return nil, "", fmt.Errorf("bad schema pointer %q", pointer)
	}
	current := any(root)
	for _, raw := range parts[:len(parts)-1] {
		part := strings.ReplaceAll(strings.ReplaceAll(raw, "~1", "/"), "~0", "~")
		switch node := current.(type) {
		case map[string]any:
			child, ok := node[part]
			if !ok {
				return nil, "", fmt.Errorf("schema pointer %q missing %q", pointer, part)
			}
			current = child
		case []any:
			index, err := parseIndex(part, len(node))
			if err != nil {
				return nil, "", err
			}
			current = node[index]
		default:
			return nil, "", fmt.Errorf("schema pointer %q crosses %T", pointer, current)
		}
	}
	last := strings.ReplaceAll(strings.ReplaceAll(parts[len(parts)-1], "~1", "/"), "~0", "~")
	return current, last, nil
}

func appendSchemaPointer(root map[string]any, pointer string, value any) error {
	arrayPointer := pointer[:strings.LastIndex(pointer, "/")]
	arrayValue, err := schemaValueAt(root, arrayPointer)
	if err != nil {
		return err
	}
	array, ok := arrayValue.([]any)
	if !ok {
		return fmt.Errorf("enum pointer %s points into %T", pointer, arrayValue)
	}
	return setSchemaPointer(root, arrayPointer, append(array, value))
}

func schemaValueAt(root map[string]any, pointer string) (any, error) {
	parent, key, err := schemaPointerParent(root, pointer)
	if err != nil {
		return nil, err
	}
	switch node := parent.(type) {
	case map[string]any:
		value, ok := node[key]
		if !ok {
			return nil, fmt.Errorf("schema pointer %q missing", pointer)
		}
		return value, nil
	case []any:
		index, err := parseIndex(key, len(node))
		if err != nil {
			return nil, err
		}
		return node[index], nil
	default:
		return nil, fmt.Errorf("schema pointer parent is %T", parent)
	}
}

func loadFixture(t *testing.T, side, name string) any {
	t.Helper()
	path := fmt.Sprintf("../../../contracts/artifact/fixtures/standalone-qa-state-v1/%s/%s", side, name)
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	value, err := strictjson.Parse(raw, maxRecord, 8)
	if err != nil {
		t.Fatal(err)
	}
	return value
}

func parseIndex(value string, length int) (int, error) {
	var index int
	if _, err := fmt.Sscanf(value, "%d", &index); err != nil || index < 0 || index >= length {
		return 0, fmt.Errorf("invalid array index %q", value)
	}
	return index, nil
}
