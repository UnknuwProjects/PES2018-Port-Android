// The camera mod (runtime/camera_mod.h): zero is the title's own
// camera byte for byte, each slider moves the eye the way its label
// says, and the extremes stay sane. Header-only arithmetic.
#include "camera_mod.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace
{
    int g_checks = 0;
    int g_failures = 0;

    void Check(bool ok, const std::string& what)
    {
        g_checks++;
        if (!ok)
        {
            g_failures++;
            std::printf("FAIL: %s\n", what.c_str());
        }
    }

    using cameramod::Apply;
    using cameramod::Camera;
    using cameramod::Params;

    // A wide-camera frame: target at the ball, eye off to the side
    // and up, the preset's own view angle.
    Camera Base() { return Camera{ { 10, 2.3f, 0 }, { 10, 7.5f, -16.5f }, 0.55f }; }

    double Distance(const Camera& c)
    {
        const double dx = c.eye[0] - c.target[0];
        const double dy = c.eye[1] - c.target[1];
        const double dz = c.eye[2] - c.target[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }
}

int main()
{
    const Camera base = Base();

    const Camera same = Apply(base, Params{});
    Check(same.eye[0] == base.eye[0] && same.eye[1] == base.eye[1] &&
              same.eye[2] == base.eye[2] && same.viewAngle == base.viewAngle,
          "zero sliders are the identity");

    Check(Apply(base, Params{ 1, 0, 0, 0 }).eye[1] > base.eye[1], "height raises");
    Check(Apply(base, Params{ -1, 0, 0, 0 }).eye[1] < base.eye[1], "height lowers");
    Check(Apply(base, Params{ -1, 0, 0, 0 }).eye[1] >= 1.0f, "eye stays over the pitch");

    Check(Distance(Apply(base, Params{ 0, 1, 0, 0 })) < Distance(base), "zoom in is closer");
    Check(Distance(Apply(base, Params{ 0, -1, 0, 0 })) > Distance(base), "zoom out is farther");
    Check(Distance(Apply(base, Params{ 0, 1, 0, 0 })) > 0.3 * Distance(base),
          "zoom in keeps its range");

    Check(Apply(base, Params{ 0, 0, 1, 0 }).viewAngle > base.viewAngle, "fov widens");
    Check(Apply(base, Params{ 0, 0, -1, 0 }).viewAngle < base.viewAngle, "fov narrows");
    Check(Apply(base, Params{ 0, 0, 5, 0 }).viewAngle <= 1.35f, "fov clamps");

    const Camera swung = Apply(base, Params{ 0, 0, 0, 1 });
    Check(std::fabs(Distance(swung) - Distance(base)) < 1e-4, "angle keeps the distance");
    Check(swung.eye[0] != base.eye[0], "angle swings the eye");
    Check(Apply(base, Params{ 0, 0, 0, -1 }).eye[0] < base.eye[0] &&
              swung.eye[0] > base.eye[0],
          "angle swings both ways");

    const Camera extreme = Apply(base, Params{ 9, 9, 9, 9 });
    Check(std::isfinite(extreme.eye[0]) && std::isfinite(extreme.eye[1]) &&
              std::isfinite(extreme.eye[2]) && extreme.eye[1] >= 1.0f,
          "out-of-range sliders clamp, never NaN");

    Camera degenerate = base;
    degenerate.eye[0] = degenerate.target[0];
    degenerate.eye[1] = degenerate.target[1];
    degenerate.eye[2] = degenerate.target[2];
    const Camera kept = Apply(degenerate, Params{ 1, 1, 1, 1 });
    Check(kept.eye[1] == degenerate.eye[1], "degenerate camera is left alone");

    // Free camera: seeded from the title camera without a jump,
    // sticks fly it, extremes clamp, reset reseeds clean.
    {
        cameramod::FreeCam free;
        const Camera seeded = free.Step(base, cameramod::FreeInput{}, 0.016);
        Check(seeded.eye[0] == base.eye[0] && seeded.eye[1] == base.eye[1] &&
                  seeded.eye[2] == base.eye[2],
              "free camera seeds without jumping");
        Check(std::fabs(seeded.target[0] - base.target[0]) < 0.01 &&
                  seeded.target[2] > seeded.eye[2],
              "free camera keeps looking at the ball");

        cameramod::FreeInput fwd; fwd.moveY = 1;
        const Camera flown = free.Step(base, fwd, 0.05);
        Check(flown.eye[2] > seeded.eye[2], "left stick up flies toward the pitch");

        cameramod::FreeInput look; look.lookX = 1;
        const double yawBefore = free.yaw;
        free.Step(base, look, 0.05);
        Check(free.yaw < yawBefore, "right stick right turns right");

        cameramod::FreeInput rise; rise.rise = 1;
        const float yBefore = free.Step(base, cameramod::FreeInput{}, 0).eye[1];
        Check(free.Step(base, rise, 0.05).eye[1] > yBefore, "trigger rises");

        cameramod::FreeInput wild; wild.moveX = wild.moveY = wild.lookY = wild.rise = 9;
        Camera end;
        for (int i = 0; i < 2000; i++) end = free.Step(base, wild, 0.05);
        Check(std::isfinite(end.eye[0]) && end.eye[1] <= 60.0f && end.eye[1] >= 0.5f &&
                  std::fabs(end.eye[0]) <= 95.0f && std::fabs(end.eye[2]) <= 75.0f &&
                  std::fabs(free.pitch) <= 1.45,
              "free camera extremes clamp, never NaN");

        cameramod::FreeInput drift; drift.moveY = 0.1;
        const Camera still = free.Step(base, drift, 0.05);
        Check(still.eye[2] == end.eye[2], "stick deadzone holds still");

        free.Reset();
        const Camera reseeded = free.Step(base, fwd, 0.05);
        Check(reseeded.eye[2] == base.eye[2], "reset reseeds from the title camera");
    }


    // Scene-camera guard: broadcast-shaped passes, square shadow
    // cameras and degenerate structs do not.
    Check(cameramod::SceneShaped(0.425f, 2.2222f, 0.9f, 250.0f, base),
          "broadcast scene camera is shaped");
    Check(!cameramod::SceneShaped(1.176f, 1.0f, 0.5f, 400.0f, base),
          "square shadow camera is left alone");
    Check(!cameramod::SceneShaped(0.0f, 2.2222f, 0.9f, 250.0f, base),
          "zero fov is left alone");
    Check(!cameramod::SceneShaped(0.425f, 2.2222f, 250.0f, 0.9f, base),
          "inverted planes are left alone");

    // Heartbeat: sticks are held only while the free camera
    // actually flies; a dead hook never freezes the player.
    Check(!cameramod::FreeAlive(100000), "no heartbeat, no stick hold");
    cameramod::StampFreeAlive(100000);
    Check(cameramod::FreeAlive(100500), "fresh heartbeat holds sticks");
    Check(!cameramod::FreeAlive(101500), "stale heartbeat releases sticks");
    Check(!cameramod::FreeAlive(99999), "future stamp does not hold");

    std::printf("camera-mod: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
