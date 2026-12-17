package hashutil

import "testing"

func TestDigestHexDeterministic(t *testing.T) {
	a := DigestHex([]byte("adaptive-local-ci"))
	b := DigestHex([]byte("adaptive-local-ci"))
	if a != b {
		t.Fatalf("expected deterministic digest, got %s vs %s", a, b)
	}
	if len(a) != 64 {
		t.Fatalf("expected 64 hex chars, got %d", len(a))
	}
}

func TestCombineSortedOrderIndependent(t *testing.T) {
	m1 := map[string]string{"b": "2", "a": "1", "c": "3"}
	m2 := map[string]string{"c": "3", "a": "1", "b": "2"}
	if CombineSorted(m1) != CombineSorted(m2) {
		t.Fatalf("CombineSorted should be insertion-order independent")
	}
}
