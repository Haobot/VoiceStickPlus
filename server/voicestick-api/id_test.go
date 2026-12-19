package main

import (
	"strings"
	"testing"
	"time"
)

func TestNewPublicIDFormat(t *testing.T) {
	id := newPublicID(time.Date(2026, 12, 19, 10, 30, 0, 0, time.UTC))
	if !strings.HasPrefix(id, "fb_") {
		t.Fatalf("id %q must start with fb_", id)
	}
	body := strings.TrimPrefix(id, "fb_")
	if len(body) != 26 {
		t.Fatalf("id body length = %d, want 26", len(body))
	}
	for _, r := range body {
		if !strings.ContainsRune(crockford, r) {
			t.Fatalf("id %q contains non-Crockford rune %q", id, r)
		}
	}
}

func TestNewPublicIDUniqueAndSortable(t *testing.T) {
	seen := make(map[string]struct{}, 2000)
	for i := 0; i < 2000; i++ {
		id := newPublicID(time.Now())
		if _, dup := seen[id]; dup {
			t.Fatalf("duplicate id %q", id)
		}
		seen[id] = struct{}{}
	}

	base := time.Date(2026, 12, 19, 0, 0, 0, 0, time.UTC)
	early := newPublicID(base)
	late := newPublicID(base.Add(time.Hour))
	if late <= early {
		t.Fatalf("later timestamp should sort after earlier: %q vs %q", late, early)
	}
}
