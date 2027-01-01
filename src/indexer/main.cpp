// lscode-index — індексатор lscode (SPEC 7.1.2, DR-57). Запускає сервер; людині й клієнту не потрібен.
#include "indexer/indexer.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace lscode;

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() == 1 && args[0] != "dump") return run_indexer(args[0]);
    if (args.size() >= 2 && args[0] == "dump") return run_dump(args[1], {args.begin() + 2, args.end()});
    std::fputs("lscode-index <State Dir>\n"
               "lscode-index dump <State Dir> files|sym|at|words|stats [argument]\n"
               "Internal program of lscode: the indexer is started by the lscode server.\n",
               stderr);
    return 2;
}
