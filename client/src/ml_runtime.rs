//! Behavioral scoring (Ring 3). Bridges extracted kinematics to a
//! confidence score consumed by `decision::evaluate_risk`.

use crate::features::MouseFeatures;

/// Placeholder inference config. Real fields (model path, input
/// normalization stats, threshold calibration) land once a model is
/// actually loaded.
#[derive(Debug, Clone, Default)]
pub struct ModelConfig {
    pub model_path: &'static str,
}

/// Scores extracted mouse kinematics, returning a confidence in `[0.0, 1.0]`
/// where 0.0 == human-consistent and 1.0 == aimbot-consistent.
///
/// Dummy heuristic: near-zero jerk at sustained high velocity is the
/// aim-assist signature (inhumanly smooth tracking); this is a stand-in
/// until a real model is wired in.
// TODO: Load ONNX/Tract model here
pub fn infer_behavior(features: &MouseFeatures) -> f32 {
    let velocity = features.velocity.abs();
    let jerk = features.jerk.abs();

    if velocity < 0.01 {
        return 0.0;
    }

    let smoothness = 1.0 - (jerk / (velocity + 1.0)).min(1.0);
    smoothness.clamp(0.0, 1.0) as f32
}
