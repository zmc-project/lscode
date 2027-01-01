#include "shape.h"

namespace geo {

Circle::Circle(double r) : radius_(r) { name_ = "circle"; }

double Circle::area() const { return 3.14159 * radius_ * radius_; }

double Circle::diameter() const { return 2 * radius_; }

} // namespace geo
