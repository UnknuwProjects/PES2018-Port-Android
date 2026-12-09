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

    std::printf("camera-mod: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
