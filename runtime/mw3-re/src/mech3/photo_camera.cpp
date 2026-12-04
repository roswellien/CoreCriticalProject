#include "mech3/photo_camera.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace mech3::photo {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFullTurn = 2.0 * kPi;
constexpr double kRadiansPerDegree = kPi / 180.0;
constexpr double kMaximumFrameSeconds = 0.25;

float finite_or(float value, float fallback = 0.0f) {
    return std::isfinite(value) ? value : fallback;
}

float held_axis(float value) { return std::clamp(finite_or(value), -1.0f, 1.0f); }

float vertical_fov(float value) {
    return std::clamp(finite_or(value, 60.0f), kMinimumVerticalFov, kMaximumVerticalFov);
}

double wrapped(double angle) { return std::remainder(angle, kFullTurn); }

double finite_coordinate(double coordinate) {
    // Supplied float positions may approach FLT_MAX. Do calculations in double and
    // saturate the published position instead of allowing a float cast to create infinity.
    constexpr double kMaximumCoordinate = std::numeric_limits<float>::max();
    return std::clamp(coordinate, -kMaximumCoordinate, kMaximumCoordinate);
}

double sinc(double angle) {
    // The limiting value avoids dividing by zero, including a stationary look axis.
    if (std::abs(angle) < 1.0e-8) {
        return 1.0 - angle * angle / 6.0;
    }
    return std::sin(angle) / angle;
}

double average_sine(double angle, double rate, double seconds) {
    const double half_turn = rate * seconds * 0.5;
    return std::sin(angle + half_turn) * sinc(half_turn);
}

double average_cosine(double angle, double rate, double seconds) {
    const double half_turn = rate * seconds * 0.5;
    return std::cos(angle + half_turn) * sinc(half_turn);
}

} // namespace

float horizontal_fov_degrees(float vertical_fov_degrees, float aspect) {
    const double valid_aspect = std::isfinite(aspect) && aspect > 0.0f ? aspect : 1.0;
    const double half_vertical_radians =
        vertical_fov(vertical_fov_degrees) * kRadiansPerDegree * 0.5;
    return static_cast<float>(2.0 * std::atan(std::tan(half_vertical_radians) * valid_aspect) /
                              kRadiansPerDegree);
}

Camera::Camera() { begin({}); }

void Camera::begin(const Pose &entry_pose) {
    mode_ = Mode::Free;
    targets_.clear();
    target_index_ = 0;
    movement_speed_ = kDefaultSpeed;
    entry_fov_degrees_ = vertical_fov(entry_pose.vertical_fov_degrees);
    pose_.vertical_fov_degrees = entry_fov_degrees_;
    for (int axis = 0; axis < 3; ++axis) {
        eye_[axis] = finite_or(entry_pose.eye[axis]);
    }
    yaw_ = wrapped(finite_or(entry_pose.yaw));
    pitch_ = std::clamp(finite_or(entry_pose.pitch), -kMaxPitch, kMaxPitch);
    roll_ = wrapped(finite_or(entry_pose.roll));
    orbit_yaw_ = orbit_pitch_ = 0.0;
    orbit_yaw_offset_ = orbit_pitch_offset_ = 0.0;
    orbit_radius_ = kMinimumOrbitRadius;
    publish_pose();
}

void Camera::set_targets(const std::vector<Target> &targets) {
    targets_.clear();
    for (const Target &target : targets) {
        const bool positioned = std::isfinite(target.centre[0]) &&
                                std::isfinite(target.centre[1]) && std::isfinite(target.centre[2]);
        if (positioned) {
            targets_.push_back(target);
        }
    }
    target_index_ = 0;
    if (mode_ == Mode::Orbit && !establish_orbit()) {
        mode_ = Mode::Free;
    }
}

bool Camera::establish_orbit() {
    if (targets_.empty()) {
        return false;
    }
    const Target &target = targets_[target_index_];
    const double delta_x = static_cast<double>(target.centre[0]) - eye_[0];
    const double delta_y = static_cast<double>(target.centre[1]) - eye_[1];
    const double delta_z = static_cast<double>(target.centre[2]) - eye_[2];
    const double radius = std::hypot(delta_x, delta_y, delta_z);
    if (radius < kMinimumOrbitRadius || radius > std::numeric_limits<float>::max()) {
        return false;
    }
    orbit_radius_ = radius;
    orbit_yaw_ = std::atan2(delta_x, delta_z);
    orbit_pitch_ = std::atan2(-delta_y, std::hypot(delta_x, delta_z));
    orbit_yaw_offset_ = wrapped(yaw_ - orbit_yaw_);
    orbit_pitch_offset_ = pitch_ - orbit_pitch_;
    return true;
}

void Camera::set_mode(Mode mode) {
    if (mode == Mode::Orbit && mode_ != Mode::Orbit) {
        if (establish_orbit()) {
            mode_ = Mode::Orbit;
        }
    } else if (mode != Mode::Orbit) {
        mode_ = Mode::Free;
    }
}

void Camera::toggle_mode() { set_mode(mode_ == Mode::Free ? Mode::Orbit : Mode::Free); }

void Camera::frame_target() {
    if (targets_.empty()) {
        return;
    }
    mode_ = Mode::Orbit;
    orbit_radius_ = kTargetFrameRadius;
    orbit_yaw_ = yaw_;
    // A level orbit at the subject's base can start under nearby terrain.
    // Framing begins above its centre; subsequent orbit input remains unrestricted.
    orbit_pitch_ = std::max(pitch_, 0.25);
    orbit_yaw_offset_ = orbit_pitch_offset_ = 0.0;
    place_orbit_eye();
    publish_pose();
}

void Camera::cycle_target(int direction) {
    if (targets_.empty()) {
        mode_ = Mode::Free;
        target_index_ = 0;
        return;
    }
    // Widen before taking the remainder so INT_MIN is also a valid previous step.
    const auto count = static_cast<long long>(targets_.size());
    const long long step = static_cast<long long>(direction) % count;
    const long long next = (static_cast<long long>(target_index_) + step + count) % count;
    target_index_ = static_cast<std::size_t>(next);
    if (mode_ == Mode::Orbit && !establish_orbit()) {
        mode_ = Mode::Free;
    }
}

void Camera::reset() {
    roll_ = 0.0;
    pose_.roll = 0.0f;
    pose_.vertical_fov_degrees = entry_fov_degrees_;
}

void Camera::publish_pose() {
    for (int axis = 0; axis < 3; ++axis) {
        eye_[axis] = finite_coordinate(eye_[axis]);
        pose_.eye[axis] = static_cast<float>(eye_[axis]);
    }
    yaw_ = wrapped(yaw_);
    roll_ = wrapped(roll_);
    pose_.yaw = static_cast<float>(yaw_);
    pose_.pitch = static_cast<float>(pitch_);
    pose_.roll = static_cast<float>(roll_);
}

void Camera::place_orbit_eye() {
    const Target &target = targets_[target_index_];
    const double flat_length = std::cos(orbit_pitch_);
    eye_[0] = target.centre[0] - orbit_radius_ * flat_length * std::sin(orbit_yaw_);
    eye_[1] = target.centre[1] + orbit_radius_ * std::sin(orbit_pitch_);
    eye_[2] = target.centre[2] - orbit_radius_ * flat_length * std::cos(orbit_yaw_);
    yaw_ = orbit_yaw_ + orbit_yaw_offset_;
    pitch_ = orbit_pitch_ + orbit_pitch_offset_;
}

void Camera::fly(float forward, float right, float up, double speed, double yaw_rate,
                 double pitch_rate, double elapsed_seconds) {
    double turning_seconds = elapsed_seconds;
    if (pitch_rate > 0.0) {
        turning_seconds = std::min(turning_seconds, (kMaxPitch - pitch_) / pitch_rate);
    } else if (pitch_rate < 0.0) {
        turning_seconds = std::min(turning_seconds, (-kMaxPitch - pitch_) / pitch_rate);
    }
    turning_seconds = std::max(0.0, turning_seconds);

    // Integrate the changing view direction, instead of moving along the end-of-frame
    // direction. Product-to-sum identities make simultaneous yaw/pitch exact. Split at
    // the pitch limit because the remainder of that frame has zero pitch velocity.
    for (int segment = 0; segment < 2; ++segment) {
        const double seconds = segment == 0 ? turning_seconds : elapsed_seconds - turning_seconds;
        const double segment_pitch_rate = segment == 0 ? pitch_rate : 0.0;
        if (seconds <= 0.0) {
            continue;
        }
        const double average_forward_x =
            0.5 * (average_sine(yaw_ + pitch_, yaw_rate + segment_pitch_rate, seconds) +
                   average_sine(yaw_ - pitch_, yaw_rate - segment_pitch_rate, seconds));
        const double average_forward_z =
            0.5 * (average_cosine(yaw_ + pitch_, yaw_rate + segment_pitch_rate, seconds) +
                   average_cosine(yaw_ - pitch_, yaw_rate - segment_pitch_rate, seconds));
        const double average_forward_y = -average_sine(pitch_, segment_pitch_rate, seconds);
        const double average_right_x = -average_cosine(yaw_, yaw_rate, seconds);
        const double average_right_z = average_sine(yaw_, yaw_rate, seconds);
        const double travel = speed * seconds;
        eye_[0] += (forward * average_forward_x + right * average_right_x) * travel;
        eye_[1] += (forward * average_forward_y + up) * travel;
        eye_[2] += (forward * average_forward_z + right * average_right_z) * travel;
        yaw_ += yaw_rate * seconds;
        pitch_ = std::clamp(pitch_ + segment_pitch_rate * seconds, -double(kMaxPitch),
                            double(kMaxPitch));
    }
}

Pose Camera::update(const Input &input, float elapsed_seconds) {
    const double seconds =
        std::clamp(double(finite_or(elapsed_seconds)), 0.0, kMaximumFrameSeconds);
    // Event counts are displacement, independent of time. Bounds prevent pow overflow
    // and loss of angular precision from malformed or implausibly large event values.
    const double speed_steps = std::clamp(double(finite_or(input.speed_steps)), -100.0, 100.0);
    movement_speed_ = static_cast<float>(
        std::clamp(movement_speed_ * std::pow(double(kSpeedStepFactor), speed_steps),
                   double(kMinimumSpeed), double(kMaximumSpeed)));
    const double fov_steps = std::clamp(double(finite_or(input.fov_steps)), -100.0, 100.0);
    const double fov_change =
        held_axis(input.fov) * kFovDegreesPerSecond * seconds - fov_steps * kFovDegreesPerStep;
    pose_.vertical_fov_degrees =
        vertical_fov(static_cast<float>(pose_.vertical_fov_degrees + fov_change));

    const double mouse_yaw =
        -std::clamp(double(finite_or(input.look_dx)), -1.0e6, 1.0e6) * kLookRadiansPerCount;
    const double mouse_pitch =
        std::clamp(double(finite_or(input.look_dy)), -1.0e6, 1.0e6) * kLookRadiansPerCount;
    const double yaw_rate = -held_axis(input.look_right) * kArrowLookRadiansPerSecond;
    const double pitch_rate = held_axis(input.look_down) * kArrowLookRadiansPerSecond;
    double speed = movement_speed_;
    if (input.fast) {
        speed *= kFastFactor;
    }
    if (input.slow) {
        speed *= kSlowFactor;
    }
    roll_ += held_axis(input.roll) * kRollRadiansPerSecond * seconds;

    if (mode_ == Mode::Free) {
        yaw_ = wrapped(yaw_ + mouse_yaw);
        pitch_ = std::clamp(pitch_ + mouse_pitch, -double(kMaxPitch), double(kMaxPitch));
        fly(held_axis(input.forward), held_axis(input.right), held_axis(input.up), speed, yaw_rate,
            pitch_rate, seconds);
    } else {
        // Polar orbit angles can reach the poles: no normalization or division by the
        // flat radius is needed. Intersect that range with the preserved view's pitch
        // limits so neither the orbit nor the displayed look accumulates hidden turns.
        const double minimum_pitch = std::max(-kPi * 0.5, -kMaxPitch - orbit_pitch_offset_);
        const double maximum_pitch = std::min(kPi * 0.5, kMaxPitch - orbit_pitch_offset_);
        const double next_yaw = wrapped(orbit_yaw_ + mouse_yaw + yaw_rate * seconds);
        const double next_pitch = std::clamp(orbit_pitch_ + mouse_pitch + pitch_rate * seconds,
                                             minimum_pitch, maximum_pitch);
        const double next_radius =
            std::max(double(kMinimumOrbitRadius),
                     orbit_radius_ - held_axis(input.forward) * speed * seconds);
        if (next_yaw != orbit_yaw_ || next_pitch != orbit_pitch_ || next_radius != orbit_radius_) {
            orbit_yaw_ = next_yaw;
            orbit_pitch_ = next_pitch;
            orbit_radius_ = next_radius;
            place_orbit_eye();
        }
    }
    publish_pose();
    return pose_;
}

} // namespace mech3::photo
