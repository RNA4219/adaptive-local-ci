package dag

import (
	"errors"
	"sort"
	"strings"

	"example.com/lci-go-workspace/pkg/hashutil"
)

// ErrCycle is returned when a dependency cycle is detected in the graph.
var ErrCycle = errors.New("dependency cycle detected")

// Graph stores module dependency edges (module -> dependencies).
type Graph struct {
	deps map[string][]string
}

// New creates an empty dependency graph.
func New() *Graph {
	return &Graph{deps: make(map[string][]string)}
}

// AddModule registers a module and its direct dependencies.
func (g *Graph) AddModule(name string, dependencies []string) {
	cp := make([]string, len(dependencies))
	copy(cp, dependencies)
	sort.Strings(cp)
	g.deps[name] = cp
	for _, d := range cp {
		if _, ok := g.deps[d]; !ok {
			g.deps[d] = nil
		}
	}
}

// ReverseClosure computes all modules transitively affected when changed modules mutate.
func (g *Graph) ReverseClosure(changed []string) []string {
	rdeps := make(map[string][]string)
	for mod, ds := range g.deps {
		for _, d := range ds {
			rdeps[d] = append(rdeps[d], mod)
		}
	}

	seen := make(map[string]bool)
	queue := make([]string, 0, len(changed))
	for _, c := range changed {
		if _, ok := g.deps[c]; ok && !seen[c] {
			seen[c] = true
			queue = append(queue, c)
		}
	}

	for len(queue) > 0 {
		cur := queue[0]
		queue = queue[1:]
		for _, parent := range rdeps[cur] {
			if !seen[parent] {
				seen[parent] = true
				queue = append(queue, parent)
			}
		}
	}

	out := make([]string, 0, len(seen))
	for k := range seen {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

// TopoSort returns a deterministic topological order or ErrCycle.
func (g *Graph) TopoSort() ([]string, error) {
	indeg := make(map[string]int, len(g.deps))
	rdeps := make(map[string][]string, len(g.deps))
	for mod, ds := range g.deps {
		if _, ok := indeg[mod]; !ok {
			indeg[mod] = 0
		}
		for _, d := range ds {
			indeg[mod]++
			rdeps[d] = append(rdeps[d], mod)
		}
	}

	var ready []string
	for mod, deg := range indeg {
		if deg == 0 {
			ready = append(ready, mod)
		}
	}
	sort.Strings(ready)

	order := make([]string, 0, len(g.deps))
	for len(ready) > 0 {
		cur := ready[0]
		ready = ready[1:]
		order = append(order, cur)
		for _, nxt := range rdeps[cur] {
			indeg[nxt]--
			if indeg[nxt] == 0 {
				ready = append(ready, nxt)
				sort.Strings(ready)
			}
		}
	}
	if len(order) != len(g.deps) {
		return nil, ErrCycle
	}
	return order, nil
}

// Fingerprint produces a deterministic SHA-256 digest of the graph topology.
func (g *Graph) Fingerprint() string {
	entries := make(map[string]string, len(g.deps))
	for mod, ds := range g.deps {
		entries[mod] = strings.Join(ds, ",")
	}
	return hashutil.CombineSorted(entries)
}
