package dag

import (
	"errors"
	"reflect"
	"testing"
)

func TestReverseClosureAndTopoSort(t *testing.T) {
	g := New()
	g.AddModule("hashutil", nil)
	g.AddModule("dag", []string{"hashutil"})
	g.AddModule("app", []string{"dag", "hashutil"})
	g.AddModule("docs", nil)

	affected := g.ReverseClosure([]string{"hashutil"})
	want := []string{"app", "dag", "hashutil"}
	if !reflect.DeepEqual(affected, want) {
		t.Fatalf("ReverseClosure(hashutil) = %v, want %v", affected, want)
	}

	order, err := g.TopoSort()
	if err != nil {
		t.Fatalf("unexpected TopoSort error: %v", err)
	}
	if len(order) != 4 {
		t.Fatalf("expected 4 modules in TopoSort, got %v", order)
	}
	if g.Fingerprint() == "" {
		t.Fatalf("expected non-empty graph fingerprint")
	}
}

func TestCycleDetection(t *testing.T) {
	g := New()
	g.AddModule("a", []string{"b"})
	g.AddModule("b", []string{"a"})

	_, err := g.TopoSort()
	if !errors.Is(err, ErrCycle) {
		t.Fatalf("expected ErrCycle, got %v", err)
	}
}
