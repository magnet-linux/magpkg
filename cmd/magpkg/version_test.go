package main

import (
	"bytes"
	"context"
	"strings"
	"testing"
)

func TestVersionCommand(t *testing.T) {
	for _, argument := range []string{"version", "--version"} {
		var output, diagnostic bytes.Buffer
		if err := runCLI(context.Background(), []string{argument}, &output, &diagnostic); err != nil {
			t.Fatal(err)
		}
		if got := strings.TrimSpace(output.String()); got != "magpkg "+version {
			t.Fatalf("version output = %q", got)
		}
		if diagnostic.Len() != 0 {
			t.Fatalf("unexpected diagnostic: %s", &diagnostic)
		}
	}
	if err := runCLI(context.Background(), []string{"version", "unexpected"}, new(bytes.Buffer), new(bytes.Buffer)); err == nil {
		t.Fatal("version accepted an unexpected argument")
	}
}
