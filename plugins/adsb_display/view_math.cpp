#include "view_math.h"
#include "adsb_display_state.h"
#include "geo_helpers.h"

#include <algorithm>
#include <cmath>
#include <numbers>

double zoom_for_span(double span_x, double span_y, int w, int h)
{
    const auto fit = [](int pixels, double tiles) {
        return std::log2(pixels / (std::max(tiles, 1e-9) * k_tile_size));
    };
    return std::clamp(std::min(fit(w, span_x), fit(h, span_y)), 2.0, 18.0);
}

double zoom_for_radius(double radius_km, double lat, int w, int h)
{
    const double side = std::max(std::min(w, h), 1);
    const double ground = k_equator_km * std::max(std::cos(lat * std::numbers::pi / 180.0), 1e-6);
    return std::clamp(std::log2(side * ground / (2.0 * k_tile_size * std::max(radius_km, 1e-3))),
                      2.0, 18.0);
}

double radius_for_zoom(double zoom, double lat, int w, int h)
{
    return std::min(w, h) / 2.0 * k_equator_km * std::cos(lat * std::numbers::pi / 180.0)
         / (k_tile_size * std::exp2(zoom));
}

void sync_radius_from_zoom(MapDisplayState* s, int map_w, int h)
{
    const double radius = radius_for_zoom(s->zoom.load(std::memory_order_relaxed),
                                          s->center_lat.load(std::memory_order_relaxed), map_w, h);
    s->radius.store(static_cast<float>(std::clamp(radius, 1.0, 5000.0)), std::memory_order_relaxed);
}

void hold_view(MapDisplayState* s)
{
    if (s->interactive_view.load(std::memory_order_acquire)) return;
    s->center_lat.store(s->last_center_lat.load(std::memory_order_relaxed), std::memory_order_relaxed);
    s->center_lon.store(s->last_center_lon.load(std::memory_order_relaxed), std::memory_order_relaxed);
    s->zoom.store(s->last_zoom.load(std::memory_order_relaxed), std::memory_order_relaxed);
    s->interactive_view.store(true, std::memory_order_release);
}

void sync_zoom_from_radius(MapDisplayState* s, int map_w, int h)
{
    s->zoom.store(static_cast<float>(zoom_for_radius(s->radius.load(std::memory_order_relaxed),
                                                     s->center_lat.load(std::memory_order_relaxed),
                                                     map_w, h)),
                  std::memory_order_relaxed);
}
