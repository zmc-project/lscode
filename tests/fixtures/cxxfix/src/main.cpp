#include "shape.h"
#include <cstdio>
#include <vector>

int use_it() {
    geo::Circle c(2.0);
    std::vector<int> v;
    v.push_back(1);
    return static_cast<int>(c.area() + c.diameter()) + c.label().size();
}

int main() {
    std::printf("%d\n", use_it());
    return 0;
}
