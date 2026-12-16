#ifndef MEP_GO_LSP_PKGDOC_H
#define MEP_GO_LSP_PKGDOC_H

// Doc comments of Go packages outside the open file, for mep's Go server
// (hover on `pkg.Name` of a workspace or dependency package, `mep-go-lsp
// --doc` / `--exports`) and the Go UI mode's Help and Exports tabs
// (language_ui_go.h). `go doc` covers the standard library and the module
// cache when the go command is installed; this reads the same sources
// without it, with mep's go/parser port (go_parse.h):
//   - the main module: the go.mod above the directory (or GOFLAGS'
//     -modfile=), its module path mapped to its root;
//   - replace directives (a local directory, or another module@version);
//   - vendor/ (preferred under GOFLAGS -mod=vendor), then the module cache
//     (GOMODCACHE, else GOPATH's first entry or ~/go, + /pkg/mod) at the
//     version go.mod requires, with the cache's !lower escaping;
//   - GOROOT/src for the standard library (GOROOT, else beside `go` on
//     PATH), then GOPATH/src.
// Rosetta's cgo binding of datamunge ships its documentation this way: a
// Go package with godoc comments.

#include "go_pkg_doc.h"
#include "go_pkg_resolve.h"

#endif  // MEP_GO_LSP_PKGDOC_H
