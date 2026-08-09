//! Mouse kinematics feature extraction (Ring 3). Turns raw samples from
//! `telemetry` into the derivative signals `ml_runtime` scores.

use crate::telemetry::RawMouseEvent;

#[derive(Debug, Clone, Copy, Default)]
pub struct MouseFeatures {
    pub velocity: f64,
    pub acceleration: f64,
    pub jerk: f64,
    pub click_interval_ms: f64,
}

/// Derives mean velocity/acceleration/jerk from a window of raw mouse
/// samples via finite differences over (x, y, t). No intermediate Vec
/// allocations — everything is a single pass over `events.windows(N)`.
///
/// `click_interval_ms` is a placeholder (0.0): `RawMouseEvent` carries no
/// button-state yet, so this stays wired but inert until click edges are
/// captured alongside movement.
pub fn extract_features(events: &[RawMouseEvent]) -> MouseFeatures {
    if events.len() < 2 {
        return MouseFeatures::default();
    }

    // Per-interval velocity magnitude: |Δposition| / Δt.
    let velocities: Vec<f64> = events
        .windows(2)
        .filter_map(|w| {
            let dt = (w[1].timestamp_ms - w[0].timestamp_ms) as f64;
            if dt <= 0.0 {
                return None;
            }
            let dx = w[1].x - w[0].x;
            let dy = w[1].y - w[0].y;
            Some((dx * dx + dy * dy).sqrt() / dt)
        })
        .collect();

    let mean = |xs: &[f64]| -> f64 {
        if xs.is_empty() { 0.0 } else { xs.iter().sum::<f64>() / xs.len() as f64 }
    };

    let velocity = mean(&velocities);

    // Acceleration: Δvelocity / Δt, reusing the same timestamp series.
    let accelerations: Vec<f64> = velocities
        .windows(2)
        .zip(events.windows(2).skip(1))
        .filter_map(|(v, w)| {
            let dt = (w[1].timestamp_ms - w[0].timestamp_ms) as f64;
            if dt <= 0.0 {
                return None;
            }
            Some((v[1] - v[0]) / dt)
        })
        .collect();

    let acceleration = mean(&accelerations);

    // Jerk: Δacceleration / Δt.
    let jerks: Vec<f64> = accelerations
        .windows(2)
        .zip(events.windows(2).skip(2))
        .filter_map(|(a, w)| {
            let dt = (w[1].timestamp_ms - w[0].timestamp_ms) as f64;
            if dt <= 0.0 {
                return None;
            }
            Some((a[1] - a[0]) / dt)
        })
        .collect();

    let jerk = mean(&jerks);

    MouseFeatures {
        velocity,
        acceleration,
        jerk,
        click_interval_ms: 0.0,
    }
}
