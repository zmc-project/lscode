pub fn fb() -> u32 { a::fa() + 1 }
use a::Area;

pub struct Tri { pub b: f64, pub h: f64 }

impl a::Area for Tri {
    fn area(&self) -> f64 { self.b * self.h / 2.0 }
}

pub fn total() -> f64 {
    let sq = a::geo::Square { side: 2.0 };
    sq.area()
}

// NOTE-1
