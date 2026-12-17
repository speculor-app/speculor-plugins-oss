#pragma once

// View-geometry helpers: relate the user-facing zoom / radius params
// to the internal viewport math. Separated from plugin.cpp so the
// event handler and the parameter setters can share them.

struct MapDisplayState;

// spans in tiles at zoom 0; clamped to the plugin's zoom range [2, 18]
double zoom_for_span(double span_x, double span_y, int w, int h);

// the zoom at which a circle of radius_km about latitude lat just fits a map (w, h); clamped to [2, 18]
double zoom_for_radius(double radius_km, double lat, int w, int h);

// the radius of the largest circle about latitude lat that a map (w, h) shows whole at zoom
double radius_for_zoom(double zoom, double lat, int w, int h);

void sync_radius_from_zoom(MapDisplayState* s, int map_w, int h);
void sync_zoom_from_radius(MapDisplayState* s, int map_w, int h);

// The view is moved by hand from here on, starting from the one on show.
void hold_view(MapDisplayState* s);
