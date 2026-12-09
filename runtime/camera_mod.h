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
#include <cmath>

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
}
