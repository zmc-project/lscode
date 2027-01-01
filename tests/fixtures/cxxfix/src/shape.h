#pragma once
#include <string>

namespace geo {

class Shape {
public:
    virtual ~Shape() = default;
    virtual double area() const = 0;
    std::string label() const { return name_; }

protected:
    std::string name_;
};

class Circle : public Shape {
public:
    explicit Circle(double r);
    double area() const override;
    double diameter() const;

private:
    double radius_;
};

} // namespace geo
