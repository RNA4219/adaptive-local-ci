package hashutil

import (
	"crypto/sha256"
	"encoding/hex"
	"sort"
	"strings"
)

// DigestHex returns the lowercase SHA-256 hex digest of data.
func DigestHex(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// CombineSorted computes a deterministic composite digest over key=value pairs.
func CombineSorted(entries map[string]string) string {
	keys := make([]string, 0, len(entries))
	for k := range entries {
		keys = append(keys, k)
	}
	sort.Strings(keys)

	var b strings.Builder
	for _, k := range keys {
		b.WriteString(k)
		b.WriteByte('=')
		b.WriteString(entries[k])
		b.WriteByte('\n')
	}
	return DigestHex([]byte(b.String()))
}
