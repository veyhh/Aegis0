//! Raw input capture (Ring 3). Feeds `features::extract_features`.

/// A single raw mouse sample as seen by the OS input pipeline.
#[derive(Debug, Clone, Copy)]
pub struct RawMouseEvent {
    pub x: f64,
    pub y: f64,
    pub timestamp_ms: u64,
}

/// Returns the most recent buffered mouse movements.
///
/// Dummy: real capture will hook `WM_INPUT`/low-level mouse hook and
/// drain a ring buffer here. For now, synthesizes a small fixed sample
/// so downstream stages (`features`, `ml_runtime`) have shape-correct
/// input to run against.
pub fn capture_mouse_events() -> Vec<RawMouseEvent> {
    vec![
        RawMouseEvent { x: 100.0, y: 100.0, timestamp_ms: 0 },
        RawMouseEvent { x: 112.0, y: 104.0, timestamp_ms: 8 },
        RawMouseEvent { x: 126.0, y: 109.0, timestamp_ms: 16 },
        RawMouseEvent { x: 141.0, y: 116.0, timestamp_ms: 24 },
        RawMouseEvent { x: 158.0, y: 124.0, timestamp_ms: 32 },
    ]
}
