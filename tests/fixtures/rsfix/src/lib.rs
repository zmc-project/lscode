/// A shape.
pub trait Shape {
    fn area(&self) -> f64;
}

/// Circle doc.
pub struct Circle { pub r: f64 }

impl Circle {
    pub fn new(r: f64) -> Circle { Circle { r } }
    pub fn diameter(&self) -> f64 { self.r * 2.0 }
}

impl Shape for Circle {
    fn area(&self) -> f64 { 3.14 * self.r * self.r }
}

pub struct Wrap<T> { pub inner: T }
impl<T: Shape> Wrap<T> {
    pub fn get(&self) -> &T { &self.inner }
}

pub fn use_it() -> f64 {
    let c = Circle::new(1.0);
    let w = Wrap { inner: c };
    w.get().area() + w.inner.diameter()
}
