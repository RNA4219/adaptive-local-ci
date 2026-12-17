package main

import (
	"strings"
	"testing"
)

func TestBuildWorkspaceSummary(t *testing.T) {
	summary, err := buildWorkspaceSummary([]string{"hashutil"})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if !strings.Contains(summary, "affected=app,dag,hashutil") {
		t.Fatalf("unexpected summary: %s", summary)
	}
}
