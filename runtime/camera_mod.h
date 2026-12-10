#pragma once
// Camera mod: the panel's height/zoom/FOV/angle sliders, applied to the
// match camera the title itself just computed (pes_hooks.cpp hooks the
// two compute functions, sub_8292A458 and sub_8292B0C0). Their output
// struct is { target xyz at +0, eye xyz at +16, view angle at +64 } --
// read off the title: the eye is built from the target by a distance
// and a direction, the angle is the preset's own (0.55 rad and kin,
// from the quadruple tables at 0x8203F578/0x8203F648: target height,
// distance, eye height, angle). The transform here only moves the eye
// around the target and scales that angle, so the title's own camera
// choice, smoothing and ball tracking stay in charge. Every slider at
// zero is the identity, byte for byte.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace cameramod
{
    struct Params
    {
        double height = 0;  // -1..1: eye height, scaled by distance
        double zoom = 0;    // -1..1: positive moves the eye closer
        double fov = 0;     // -1..1: view angle scale
        double angle = 0;   // -1..1: swing the eye around the target
    };

    inline Params Clamped(Params p)
    {
        auto clamp = [](double v) { return std::clamp(v, -1.0, 1.0); };
        return { clamp(p.height), clamp(p.zoom), clamp(p.fov), clamp(p.angle) };
    }

    inline bool Active(const Params& p)
    {
        return p.height != 0 || p.zoom != 0 || p.fov != 0 || p.angle != 0;
    }

    struct Camera
    {
        float target[3];
        float eye[3];
        float viewAngle;  // radians, the title's own
    };

    // Identity at zero. Zoom and height keep the eye on its side of the
    // target and above the pitch; the angle swing is bounded so the
    // camera never ends up behind the goal it was watching.
    inline Camera Apply(Camera camera, Params raw)
    {
        const Params p = Clamped(raw);
        if (!Active(p)) return camera;
        double dx = double(camera.eye[0]) - camera.target[0];
        double dy = double(camera.eye[1]) - camera.target[1];
        double dz = double(camera.eye[2]) - camera.target[2];
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(distance > 0.01) || !std::isfinite(distance)) return camera;

        // Swing around the target first (yaw), at most about 35 degrees.
        if (p.angle != 0)
        {
            const double swing = p.angle * 0.61;
            const double c = std::cos(swing), s = std::sin(swing);
            const double nx = dx * c - dz * s;
            const double nz = dx * s + dz * c;
            dx = nx;
            dz = nz;
        }
        // Zoom: positive is closer, the eye keeps 35%..190% of its range.
        const double range = std::clamp(1.0 - 0.55 * p.zoom, 0.35, 1.9);
        dx *= range;
        dy *= range;
        dz *= range;
        // Height: raise or lower the eye by up to 45% of the distance,
        // never below a metre over the target's own height.
        dy += p.height * 0.45 * distance;
        dy = std::max(dy, 1.0 - double(camera.target[1]));
        camera.eye[0] = float(double(camera.target[0]) + dx);
        camera.eye[1] = float(double(camera.target[1]) + dy);
        camera.eye[2] = float(double(camera.target[2]) + dz);
        // FOV: scale the title's view angle, kept inside sane bounds.
        if (p.fov != 0 && camera.viewAngle > 0.05f)
            camera.viewAngle = float(std::clamp(
                double(camera.viewAngle) * (1.0 + 0.45 * p.fov), 0.15, 1.35));
        return camera;
    }

    // Free camera: an eye the player flies with the sticks while the
    // title keeps computing its own camera underneath. Seeded from
    // that camera the first frame, so switching it on never jumps;
    // switching it off just stops writing, and the title's camera is
    // back exactly as computed. Left stick moves, right stick looks,
    // triggers sink and rise.
    // The scene camera sub_834AB788 consumes each frame: eye +0,
    // target +12, up +24, near +36, far +40, fov +48, aspect +52.
    // Only the broadcast-shaped ones are ours to move: square
    // shadow/secondary cameras and degenerate structs pass through.
    inline bool SceneShaped(float fov, float aspect, float nearPlane,
                            float farPlane, const Camera& camera)
    {
        if (!(aspect > 1.2f && aspect < 3.2f)) return false;
        if (!(fov > 0.05f && fov < 1.6f)) return false;
        if (!(nearPlane > 0.0f && farPlane > nearPlane)) return false;
        double d2 = 0;
        for (int i = 0; i < 3; i++)
        {
            const double d = double(camera.eye[i]) - camera.target[i];
            if (!std::isfinite(d)) return false;
            d2 += d * d;
        }
        return d2 > 0.01 && d2 < 40000.0;
    }

    // Free-camera heartbeat: the hook stamps it every frame it
    // actually flies the camera. Input holds the guest's sticks
    // still only while this is fresh, so a free camera that never
    // reaches a live hook can never freeze the player (the
    // beta-836d038 bug: sticks held, camera unmoved).
    inline std::atomic<int64_t>& FreeHeartbeatMs()
    {
        static std::atomic<int64_t> stamp{ 0 };
        return stamp;
    }
    inline void StampFreeAlive(int64_t nowMs)
    {
        FreeHeartbeatMs().store(nowMs, std::memory_order_relaxed);
    }
    inline bool FreeAlive(int64_t nowMs)
    {
        const int64_t stamp = FreeHeartbeatMs().load(std::memory_order_relaxed);
        return stamp != 0 && nowMs - stamp >= 0 && nowMs - stamp < 1000;
    }

    struct FreeInput
    {
        double moveX = 0, moveY = 0;  // left stick, -1..1, Y up
        double lookX = 0, lookY = 0;  // right stick, -1..1, Y up
        double rise = 0;              // -1..1, triggers
    };

    struct FreeCam
    {
        bool seeded = false;
        double eye[3]{};
        double yaw = 0;    // around Y, 0 looking down -Z
        double pitch = 0;  // up positive

        void Reset() { seeded = false; }

        // One frame: seed from the title's camera when fresh, fly by
        // dt seconds, answer the camera to write back.
        Camera Step(const Camera& title, FreeInput in, double dt)
        {
            if (!seeded)
            {
                for (int i = 0; i < 3; i++) eye[i] = title.eye[i];
                const double dx = double(title.target[0]) - eye[0];
                const double dy = double(title.target[1]) - eye[1];
                const double dz = double(title.target[2]) - eye[2];
                const double flat = std::sqrt(dx * dx + dz * dz);
                if (flat < 0.01 || !std::isfinite(flat)) return title;
                yaw = std::atan2(-dx, -dz);
                pitch = std::clamp(std::atan2(dy, flat), -1.45, 1.45);
                seeded = true;
                dt = 0;  // the seed frame itself does not move
            }
            dt = std::clamp(dt, 0.0, 0.05);
            auto dead = [](double v) {
                v = std::clamp(v, -1.0, 1.0);
                return std::fabs(v) < 0.15 ? 0.0 : v;
            };
            yaw -= dead(in.lookX) * 1.9 * dt;
            pitch = std::clamp(pitch + dead(in.lookY) * 1.4 * dt, -1.45, 1.45);
            const double speed = 20.0 * dt;
            const double fx = -std::sin(yaw), fz = -std::cos(yaw);
            const double rx = -fz, rz = fx;
            eye[0] += (fx * dead(in.moveY) + rx * dead(in.moveX)) * speed;
            eye[2] += (fz * dead(in.moveY) + rz * dead(in.moveX)) * speed;
            eye[1] += std::clamp(in.rise, -1.0, 1.0) * speed * 0.7;
            eye[0] = std::clamp(eye[0], -95.0, 95.0);
            eye[1] = std::clamp(eye[1], 0.5, 60.0);
            eye[2] = std::clamp(eye[2], -75.0, 75.0);
            Camera out = title;
            const double cp = std::cos(pitch);
            for (int i = 0; i < 3; i++) out.eye[i] = float(eye[i]);
            out.target[0] = float(eye[0] + fx * cp * 10.0);
            out.target[1] = float(eye[1] + std::sin(pitch) * 10.0);
            out.target[2] = float(eye[2] + fz * cp * 10.0);
            return out;
        }
    };
}
