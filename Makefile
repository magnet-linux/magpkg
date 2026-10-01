GO ?= go
VERSION ?= $(shell if test -f RELEASE; then sed -n 's/^version=//p' RELEASE; else printf dev; fi)

all:
	mkdir -p out
	CGO_ENABLED=0 $(GO) build -mod=readonly -trimpath -buildvcs=false -ldflags='-s -w -X main.version=$(VERSION)' -o out/magpkg ./cmd/magpkg

test:
	$(GO) test ./...

test-sandbox:
	test -n "$(BOOTSTRAP_ARCHIVE)"
	$(GO) test ./pkgstore -magpkg-test-bootstrap-archive "$(BOOTSTRAP_ARCHIVE)"

man:
	$(MAKE) -C man

.PHONY: all test test-sandbox man
