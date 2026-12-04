package native_state

import "testing"

const (
	enrollmentReady        = "READY"
	enrollmentAllowed      = "FIRST_ENROLLMENT_ALLOWED"
	enrollmentExists       = "STATE_EXISTS"
	enrollmentMissing      = "STATE_MISSING"
	enrollmentCorrupt      = "STATE_CORRUPT"
	enrollmentBindingError = "STATE_BINDING"
)

type enrollmentMarker struct {
	Present     bool
	Environment string
	InitialRoot transitionIdentity
}

type trustedRootSource struct {
	InitialRoot  transitionIdentity
	CurrentRoot  transitionIdentity
	Chain        []transitionIdentity
	Kind         string
	ChainValid   bool
	InputPresent bool
}

type enrollmentRequest struct {
	Environment       string
	Explicit          bool
	FreshStoreKnown   bool
	Operation         string
	OperationRoot     transitionIdentity
	TrustedRootSource trustedRootSource
}

// checkEnrollmentBinding is a test-only model example of V1 enrollment binding.
// It does not prove that a provider or native store enforces these outcomes.
func checkEnrollmentBinding(marker enrollmentMarker, record *transitionState, request enrollmentRequest) string {
	if request.Explicit {
		if marker.Present {
			if record == nil {
				return enrollmentMissing
			}
			if result := checkEnrollmentBinding(marker, record, enrollmentRequest{
				Environment: request.Environment, TrustedRootSource: request.TrustedRootSource,
			}); result != enrollmentReady {
				return result
			}
			return enrollmentExists
		}
		if record != nil {
			return enrollmentCorrupt
		}
		if !request.FreshStoreKnown || request.Environment != "test" || !trustedSourceStartsAtCurrent(request.TrustedRootSource) {
			return enrollmentMissing
		}
		return enrollmentAllowed
	}

	if !marker.Present && record == nil {
		return enrollmentMissing
	}
	if marker.Present && record == nil {
		return enrollmentMissing
	}
	if !marker.Present || record == nil {
		return enrollmentCorrupt
	}
	if marker.Environment != "test" || request.Environment != marker.Environment || record.Environment != marker.Environment {
		return enrollmentBindingError
	}
	if marker.InitialRoot != request.TrustedRootSource.InitialRoot || !trustedCurrentRootSource(request.TrustedRootSource) {
		return enrollmentBindingError
	}
	chain := request.TrustedRootSource.Chain
	if len(chain) == 0 && request.TrustedRootSource.InitialRoot == request.TrustedRootSource.CurrentRoot {
		chain = []transitionIdentity{request.TrustedRootSource.InitialRoot}
	}
	index := -1
	for i, root := range chain {
		if root == record.Root {
			index = i
			break
		}
	}
	if index < 0 {
		return enrollmentBindingError
	}
	if index == len(chain)-1 {
		return enrollmentReady
	}
	if request.Operation == "RotateRoot" && index+1 < len(chain) && request.OperationRoot == chain[index+1] {
		return enrollmentReady
	}
	return enrollmentBindingError
}

func trustedSourceStartsAtCurrent(source trustedRootSource) bool {
	return source.InputPresent && source.ChainValid && source.Kind == "approved-disposable-anchor" && source.InitialRoot == source.CurrentRoot
}

func trustedCurrentRootSource(source trustedRootSource) bool {
	if !source.InputPresent || !source.ChainValid {
		return false
	}
	if source.InitialRoot == source.CurrentRoot {
		return source.Kind == "approved-disposable-anchor"
	}
	if source.Kind != "authenticated-rotation-chain" || len(source.Chain) < 2 || source.Chain[0] != source.InitialRoot || source.Chain[len(source.Chain)-1] != source.CurrentRoot {
		return false
	}
	for i := 1; i < len(source.Chain); i++ {
		if source.Chain[i].Version != source.Chain[i-1].Version+1 {
			return false
		}
	}
	return true
}

func TestEnrollmentAndCurrentRootBinding(t *testing.T) {
	initialRoot := transitionIdentity{Version: 1, SHA256: digest('a'), Length: 2829}
	rotatedRoot := transitionIdentity{Version: 2, SHA256: digest('b'), Length: 1200}
	validSource := trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "approved-disposable-anchor", ChainValid: true, InputPresent: true}
	state := readTransitionFixture(t)
	state.Root = initialRoot
	marker := enrollmentMarker{Present: true, Environment: "test", InitialRoot: initialRoot}
	rotatedState := state
	rotatedState.Root = rotatedRoot
	foreignState := state
	foreignState.Root = transitionIdentity{Version: 3, SHA256: digest('c'), Length: 1200}
	rotatedSource := trustedRootSource{InitialRoot: initialRoot, CurrentRoot: rotatedRoot, Chain: []transitionIdentity{initialRoot, rotatedRoot}, Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true}
	wrongEnvironmentState := state
	wrongEnvironmentState.Environment = "local"
	if got := checkTransition(state, rotatedState, transitionRotateRoot); got != "" {
		t.Fatalf("root rotation setup rejected: %s", got)
	}

	tests := []struct {
		name    string
		marker  enrollmentMarker
		record  *transitionState
		request enrollmentRequest
		want    string
	}{
		{
			name:    "no marker or record on ordinary startup is not implicit enrollment",
			request: enrollmentRequest{Environment: "test"},
			want:    enrollmentMissing,
		},
		{
			name: "explicit first enrollment uses independent disposable test root",
			request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true,
				TrustedRootSource: validSource},
			want: enrollmentAllowed,
		},
		{
			name: "test enum alone does not grant enrollment authority",
			request: enrollmentRequest{Environment: "test", Explicit: true,
				TrustedRootSource: validSource},
			want: enrollmentMissing,
		},
		{name: "local enrollment is outside V1 authority", request: enrollmentRequest{Environment: "local", Explicit: true, FreshStoreKnown: true, TrustedRootSource: validSource}, want: enrollmentMissing},
		{name: "staging enrollment is outside V1 authority", request: enrollmentRequest{Environment: "staging", Explicit: true, FreshStoreKnown: true, TrustedRootSource: validSource}, want: enrollmentMissing},
		{name: "production enrollment is outside V1 authority", request: enrollmentRequest{Environment: "production", Explicit: true, FreshStoreKnown: true, TrustedRootSource: validSource}, want: enrollmentMissing},
		{name: "artifact supplied root cannot enroll", request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true, TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "artifact", ChainValid: true, InputPresent: true}}, want: enrollmentMissing},
		{name: "target supplied root cannot enroll", request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true, TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "target", ChainValid: true, InputPresent: true}}, want: enrollmentMissing},
		{name: "package supplied root cannot enroll", request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true, TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "package", ChainValid: true, InputPresent: true}}, want: enrollmentMissing},
		{name: "temporary file supplied root cannot enroll", request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true, TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "temporary-file", ChainValid: true, InputPresent: true}}, want: enrollmentMissing},
		{name: "stored data supplied root cannot enroll", request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true, TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: initialRoot, Kind: "stored-data", ChainValid: true, InputPresent: true}}, want: enrollmentMissing},
		{
			name:   "record exists without marker fails closed",
			record: &state, request: enrollmentRequest{Environment: "test"}, want: enrollmentCorrupt,
		},
		{
			name:   "explicit first enrollment does not adopt record without marker",
			record: &state,
			request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true,
				TrustedRootSource: validSource},
			want: enrollmentCorrupt,
		},
		{
			name:   "marker without record after crash or record deletion stays missing",
			marker: marker, request: enrollmentRequest{Environment: "test"}, want: enrollmentMissing,
		},
		{
			name:   "explicit enrollment does not retry marker-only crash state",
			marker: marker,
			request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true,
				TrustedRootSource: validSource},
			want: enrollmentMissing,
		},
		{
			name:   "marker binds anchor and record binds current root",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource}, want: enrollmentReady,
		},
		{
			name:   "existing enrollment cannot be repeated",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true,
				TrustedRootSource: validSource},
			want: enrollmentExists,
		},
		{
			name:   "existing enrollment with mismatched root is not reported as valid state",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", Explicit: true, FreshStoreKnown: true,
				TrustedRootSource: trustedRootSource{InitialRoot: initialRoot, CurrentRoot: rotatedRoot,
					Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true}},
			want: enrollmentBindingError,
		},
		{
			name:   "rotated current root reopens from authenticated chain identity",
			marker: marker, record: &rotatedState,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: rotatedRoot, Chain: []transitionIdentity{initialRoot, rotatedRoot}, Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true}},
			want: enrollmentReady,
		},
		{
			name:   "rotated record does not bind to original root as current",
			marker: marker, record: &rotatedState,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:   "current root digest mismatch fails binding",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: transitionIdentity{Version: 1, SHA256: digest('c'), Length: 2829}, Kind: "approved-disposable-anchor",
				ChainValid: true, InputPresent: true}},
			want: enrollmentBindingError,
		},
		{
			name:   "current root version mismatch fails binding",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: transitionIdentity{Version: 2, SHA256: initialRoot.SHA256, Length: initialRoot.Length}, Kind: "authenticated-rotation-chain",
				ChainValid: true, InputPresent: true}},
			want: enrollmentBindingError,
		},
		{
			name:   "current root length mismatch fails binding",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: transitionIdentity{Version: 1, SHA256: initialRoot.SHA256, Length: 1001}, Kind: "approved-disposable-anchor",
				ChainValid: true, InputPresent: true}},
			want: enrollmentBindingError,
		},
		{
			name:   "unverified rotation chain fails binding",
			marker: marker,
			record: &rotatedState,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: rotatedRoot, Chain: []transitionIdentity{initialRoot, rotatedRoot}, Kind: "authenticated-rotation-chain", ChainValid: false, InputPresent: true}},
			want: enrollmentBindingError,
		},
		{
			name:   "marker-only startup environment mismatch fails closed",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "production", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:   "marker environment mismatch fails binding",
			marker: enrollmentMarker{Present: true, Environment: "local", InitialRoot: initialRoot}, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:   "record environment mismatch fails binding",
			marker: marker, record: &wrongEnvironmentState,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:    "marker initial root mismatch fails binding",
			marker:  enrollmentMarker{Present: true, Environment: "test", InitialRoot: transitionIdentity{Version: 1, SHA256: digest('c'), Length: 2829}},
			record:  &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:    "marker initial root version mismatch fails binding",
			marker:  enrollmentMarker{Present: true, Environment: "test", InitialRoot: transitionIdentity{Version: 2, SHA256: initialRoot.SHA256, Length: initialRoot.Length}},
			record:  &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:    "marker initial root length mismatch fails binding",
			marker:  enrollmentMarker{Present: true, Environment: "test", InitialRoot: transitionIdentity{Version: initialRoot.Version, SHA256: initialRoot.SHA256, Length: initialRoot.Length + 1}},
			record:  &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: validSource},
			want:    enrollmentBindingError,
		},
		{
			name:   "restart one root behind authenticated chain permits only immediate RotateRoot",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", Operation: "RotateRoot", OperationRoot: rotatedRoot, TrustedRootSource: rotatedSource},
			want:    enrollmentReady,
		},
		{
			name:   "restart one root behind authenticated chain rejects ordinary operation",
			marker: marker, record: &state,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: rotatedSource},
			want:    enrollmentBindingError,
		},
		{
			name:   "record root absent from authenticated chain fails binding",
			marker: marker, record: &foreignState,
			request: enrollmentRequest{Environment: "test", TrustedRootSource: trustedRootSource{
				InitialRoot: initialRoot, CurrentRoot: rotatedRoot, Chain: []transitionIdentity{initialRoot, rotatedRoot}, Kind: "authenticated-rotation-chain", ChainValid: true, InputPresent: true,
			}},
			want: enrollmentBindingError,
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			if got := checkEnrollmentBinding(tc.marker, tc.record, tc.request); got != tc.want {
				t.Fatalf("result = %s, want %s", got, tc.want)
			}
		})
	}
}
