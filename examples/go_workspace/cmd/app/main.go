package main

import (
	"fmt"
	"strings"

	"example.com/lci-go-workspace/pkg/dag"
	"example.com/lci-go-workspace/pkg/hashutil"
)

func buildWorkspaceSummary(changed []string) (string, error) {
	g := dag.New()
	g.AddModule("hashutil", nil)
	g.AddModule("dag", []string{"hashutil"})
	g.AddModule("app", []string{"dag", "hashutil"})

	order, err := g.TopoSort()
	if err != nil {
		return "", err
	}
	affected := g.ReverseClosure(changed)
	planDigest := hashutil.DigestHex([]byte(strings.Join(affected, "|") + "@" + g.Fingerprint()))
	return fmt.Sprintf("order=%s affected=%s digest=%s",
		strings.Join(order, ","),
		strings.Join(affected, ","),
		planDigest[:12],
	), nil
}

func main() {
	summary, err := buildWorkspaceSummary([]string{"hashutil"})
	if err != nil {
		panic(err)
	}
	fmt.Println(summary)
}
