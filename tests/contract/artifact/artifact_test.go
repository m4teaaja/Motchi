package artifact

import (
	"path/filepath"
	"testing"

	"github.com/m4teaaja/Motchi/tests/contract/internal/strictjson"
)

var fixtures = filepath.Join("..", "..", "..", "contracts", "artifact", "fixtures")

func TestEvidenceCorpus(t *testing.T) {
	strictjson.RunCorpus(t, filepath.Join(fixtures, "evidence"), ValidateEvidence)
}

func TestAssignmentCorpus(t *testing.T) {
	strictjson.RunCorpus(t, filepath.Join(fixtures, "assignment"), ValidateAssignment)
}
