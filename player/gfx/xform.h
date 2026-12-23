#pragma once

#include "../core/fx.h"
#include "canvas.h"
#include "warp.h"

namespace fd {

void mat3_mul(const double* a, const double* b, double* out);
bool mat3_invert(const double* a, double* out);

struct Hom {
    float h[9] = {};

    static Hom of(const double* m)
    {
        Hom o;
        for (int i = 0; i < 9; i++)
            o.h[i] = (float)m[i];
        return o;
    }
    bool operator==(const Hom& o) const
    {
        for (int i = 0; i < 9; i++)
            if (h[i] != o.h[i])
                return false;
        return true;
    }
};

struct Xform {
    fx x = 0, y = 0;
    fx scale = kOne;
    fx angle = 0;
    int hinge = 0, d = 1;
    bool swivel = false;
    bool cam = false;
    int eye = 0;
    const Hom* hom = nullptr;
    int cx = 0;
    int z = 0;

    static Xform at(fx x, fx y)
    {
        Xform f;
        f.x = x;
        f.y = y;
        return f;
    }
    static Xform of(const Projection& p)
    {
        Xform f;
        f.x = p.x;
        f.y = p.y;
        f.scale = p.scale;
        f.angle = p.angle;
        f.hinge = p.hinge;
        f.d = p.d;
        return f;
    }
    static Xform homography(const Hom* m)
    {
        Xform f;
        f.hom = m;
        return f;
    }
    Projection projection() const { return {x, y, scale, angle, hinge, d}; }
    bool plain() const { return scale == kOne && angle == 0 && !hom; }
    int rows_y() const { return rows_y_; }
    bool still() const { return x == 0 && y == 0 && rows_y_ == 0; }
    int camera() const { return cam ? cx : swivel ? 0 : hinge; }
    bool front() const;
    bool operator==(const Xform& o) const
    {
        if (!hom != !o.hom || (hom && !(*hom == *o.hom)))
            return false;
        return x == o.x && y == o.y && rows_y_ == o.rows_y_ && scale == o.scale && angle == o.angle &&
               hinge == o.hinge && d == o.d && swivel == o.swivel && eye == o.eye && camera() == o.camera() && z == o.z;
    }
    bool operator!=(const Xform& o) const { return !(*this == o); }
    void inverse(double* m, bool kernel = false) const;
    void forward(double* m, bool kernel = false) const;

private:
    friend struct Frame;
    static Xform rows(int y)
    {
        Xform f;
        f.rows_y_ = y;
        return f;
    }
    int rows_y_ = 0;
};

Rect xform_bounds(const Xform& f, Rect r);

}
