//! Risk fusion (Ring 3). Combines the ML behavioral score with kernel-side
//! handle-hijacking alerts into a single enforcement decision. Never bans
//! on ML confidence alone — kernel corroboration is required to act.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    Monitor,
    TerminateGame,
}

const ML_CONFIDENCE_THRESHOLD: f32 = 0.90;

/// Fuses ML behavioral confidence with kernel handle-hijack alert count.
///
/// `ml_confidence` alone is circumstantial (mouse-smoothing false
/// positives happen); `kernel_alerts` alone is circumstantial (debuggers,
/// overlays). Only the conjunction — a high-confidence aimbot signature
/// *and* a live kernel-observed handle-duplication attempt — crosses the
/// bar for termination.
pub fn evaluate_risk(ml_confidence: f32, kernel_alerts: u32) -> Action {
    if ml_confidence > ML_CONFIDENCE_THRESHOLD && kernel_alerts > 0 {
        Action::TerminateGame
    } else {
        Action::Monitor
    }
}
