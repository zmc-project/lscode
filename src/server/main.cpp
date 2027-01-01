// lscode — один language server на всі мови (doc/PRD-lscode.md, doc/SPEC-lscode.md, doc/integration.md).
// Запуск — без аргументів, LSP через stdin/stdout (SPEC 4, DR-53).
#include "lscode_config.h"
#include "server/server.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc > 1) {
        std::fprintf(stderr,
                     "lscode %s: the LSP server takes no arguments (stdin/stdout), got: %s\n"
                     "How to connect a client: /usr/share/doc/lscode/integration.md.gz\n",
                     LSCODE_VERSION, argv[1]);
        return 2;
    }
    lscode::Server s;
    return s.run();
}
