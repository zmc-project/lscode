pub fn fa() -> u32 { 1 }
pub mod geo;

/// Площа фігури.
pub trait Area {
    fn area(&self) -> f64;
}
