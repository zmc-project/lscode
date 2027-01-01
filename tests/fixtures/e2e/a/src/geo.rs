use crate::Area;

pub struct Square { pub side: f64 }

impl Square {
    pub fn diagonal(&self) -> f64 { self.side * 1.41 }
}

impl Area for Square {
    fn area(&self) -> f64 { self.side * self.side }
}
