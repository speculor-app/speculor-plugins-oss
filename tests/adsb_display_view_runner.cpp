// adsb_display's view without a display: where the map looks, what a press,
// a drag and a click do to it, and what it draws where.
//
// The tile server is unreachable, so tiles are placeholders but for those a
// check puts in the cache, which is a scratch folder for the whole run. The
// airport and airspace layers are off.
//
// usage: spc_adsb_display_view_tests <path-to-adsb_display>

// before the harness, whose windows.h would otherwise define min and max
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif

#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <speculor/param_dispatch.h>
#include <speculor/schema_storage.h>
#include <speculor/table_helpers.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::printf("  %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

constexpr double kPi = std::numbers::pi;
constexpr double kEquatorKm = 2.0 * kPi * 6371.0;
constexpr int kW = 900, kH = 560;
constexpr int kMapW = kW - 220;  // List Width's default goes to the list beside the map
constexpr const char* kServer = "127.0.0.1:9";

double tile_x(double lon, double zoom) { return (lon + 180.0) / 360.0 * std::exp2(zoom); }
double tile_y(double lat, double zoom)
{
    const double r = lat * kPi / 180.0;
    return (1.0 - std::log(std::tan(r) + 1.0 / std::cos(r)) / kPi) / 2.0 * std::exp2(zoom);
}
double lon_of(double tx, double zoom) { return tx / std::exp2(zoom) * 360.0 - 180.0; }
double lat_of(double ty, double zoom)
{
    return std::atan(std::sinh(kPi - 2.0 * kPi * ty / std::exp2(zoom))) * 180.0 / kPi;
}

// Web Mercator on the sphere distances are measured on; the radius reaches from the centre to the nearer edge
double zoom_for_radius(double km, double lat, int w = kMapW, int h = kH)
{
    return std::log2(std::min(w, h) * kEquatorKm * std::cos(lat * kPi / 180.0) / (2.0 * 256.0 * km));
}
double radius_for_zoom(double zoom, double lat, int w = kMapW, int h = kH)
{
    return std::min(w, h) / 2.0 * kEquatorKm * std::cos(lat * kPi / 180.0) / (256.0 * std::exp2(zoom));
}
double pixels_per_km(double lat, double zoom)
{
    return std::exp2(zoom) * 256.0 / (kEquatorKm * std::cos(lat * kPi / 180.0));
}

// where a drag of dx pixels from a view centred on (lat, lon) at zoom leaves the centre
double dragged_lon(double lon, double zoom, double dx) { return lon_of(tile_x(lon, zoom) - dx / 256.0, zoom); }

bool close_to(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

struct Plane {
    uint32_t icao;
    double lat, lon;
    int32_t alt = 5000;
};

// The address and the position, and with `full` what a decoder sends besides
// but the registration.
class Table {
public:
    explicit Table(bool full = true) : full_(full)
    {
        schema_.add_field("icao_addr", SPC_FIELD_UINT32);
        schema_.add_field("latitude", SPC_FIELD_FLOAT64);
        schema_.add_field("longitude", SPC_FIELD_FLOAT64);
        if (full_) {
            schema_.add_field("callsign", SPC_FIELD_STRING32);
            schema_.add_field("alt_baro", SPC_FIELD_INT32);
            schema_.add_field("ground_speed", SPC_FIELD_FLOAT);
            schema_.add_field("track", SPC_FIELD_FLOAT);
            schema_.add_field("is_on_ground", SPC_FIELD_BOOL);
        }
        uint32_t stride = 0;
        spc_schema_compute_offsets(schema_.get(), off_, &stride);
        spc_table_init(&t, stride, schema_.get());
    }
    ~Table() { spc_table_free(&t); }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    void fill(const std::vector<Plane>& planes)
    {
        (void)spc_table_resize(&t, static_cast<uint32_t>(planes.size()));
        for (uint32_t i = 0; i < planes.size(); ++i) {
            const Plane& p = planes[i];
            spc_table_set_uint32(&t, i, off_[0], p.icao);
            spc_table_set_float64(&t, i, off_[1], p.lat);
            spc_table_set_float64(&t, i, off_[2], p.lon);
            if (!full_) continue;
            spc_table_set_string(&t, i, off_[3], "TEST1", 32);
            spc_table_set_int32(&t, i, off_[4], p.alt);
            spc_table_set_float(&t, i, off_[5], 300.f);
            spc_table_set_float(&t, i, off_[6], 90.f);
            spc_table_set_bool(&t, i, off_[7], 0);
        }
    }

    SpcTable t{};

private:
    spc::SchemaStorage schema_;
    uint32_t off_[SPC_SCHEMA_MAX_FIELDS]{};
    bool full_;
};

class Gps {
public:
    Gps(double lat, double lon)
    {
        schema_.add_field("latitude", SPC_FIELD_FLOAT64);
        schema_.add_field("longitude", SPC_FIELD_FLOAT64);
        uint32_t off[SPC_SCHEMA_MAX_FIELDS]{};
        uint32_t stride = 0;
        spc_schema_compute_offsets(schema_.get(), off, &stride);
        spc_table_init(&t, stride, schema_.get());
        (void)spc_table_resize(&t, 1);
        spc_table_set_float64(&t, 0, off[0], lat);
        spc_table_set_float64(&t, 0, off[1], lon);
    }
    ~Gps() { spc_table_free(&t); }
    Gps(const Gps&) = delete;
    Gps& operator=(const Gps&) = delete;

    SpcTable t{};

private:
    spc::SchemaStorage schema_;
};

struct Frame {
    int w = 0, h = 0;
    uint64_t sequence = 0;
    std::vector<uint8_t> rgb;

    const uint8_t* at(int x, int y) const { return &rgb[(static_cast<size_t>(y) * w + x) * 3]; }
    bool is(int x, int y, uint8_t r, uint8_t g, uint8_t b) const
    {
        const uint8_t* p = at(x, y);
        return p[0] == r && p[1] == g && p[2] == b;
    }
    bool same(const Frame& o, int x0, int y0, int x1, int y1) const
    {
        for (int y = y0; y < y1; ++y)
            if (std::memcmp(at(x0, y), o.at(x0, y), static_cast<size_t>(x1 - x0) * 3) != 0) return false;
        return true;
    }
};

// How often the plugin gave the host each of its parameters.
std::map<uint32_t, int> pushes;
int (*host_set_param)(SpcHost*, uint32_t, const SpcValue*) = nullptr;
int count_push(SpcHost* host, uint32_t param, const SpcValue* value)
{
    ++pushes[param];
    return host_set_param(host, param, value);
}

using Setting = std::pair<const char*, double>;

class Node {
public:
    // `settings` are given before start, as a project's are
    bool open(const std::string& path, const std::vector<Setting>& settings, Table* table, int w = kW, int h = kH)
    {
        w_ = w;
        h_ = h;
        if (!p_.load(path) || !p_.create()) {
            std::printf("  cannot load %s: %s\n", path.c_str(), p_.error().c_str());
            return false;
        }
        host_.serve_tables(p_.descriptor());
        host_.serve_params(p_.params());
        SpcHost* services = host_.services();
        host_set_param = services->set_param;
        services->set_param = &count_push;
        p_.set_host_services(services);
        if (table) host_.as_input(0, table->t);
        const std::vector<Setting> common = {
            {"width", static_cast<double>(w)}, {"height", static_cast<double>(h)},
            {"map_style", 5}, {"show_airports", 0}, {"show_airspace", 0},
        };
        for (const auto* list : {&common, &settings})
            for (const auto& [name, value] : *list)
                if (!set(name, value)) {
                    std::printf("  cannot set %s\n", name);
                    return false;
                }
        SpcParameterDesc d{};
        if (p_.get_parameter("custom_server", &d) != 0) return false;
        std::snprintf(d.string_val.value, sizeof(d.string_val.value), "%s", kServer);
        if (p_.set_parameter("custom_server", &d) != 0) return false;
        pushes.clear();
        return p_.start() == 0;
    }
    ~Node() { p_.stop(); }

    void lend_gps(Gps& gps) { host_.as_input(2, gps.t); }

    bool set(const char* name, double value)
    {
        SpcParameterDesc d{};
        if (p_.get_parameter(name, &d) != 0) return false;
        switch (d.type) {
        case SPC_PARAM_BOOL: d.bool_val.value = static_cast<int32_t>(value); break;
        case SPC_PARAM_INT: d.int_val.value = static_cast<int32_t>(value); break;
        case SPC_PARAM_ENUM: d.enum_val.value = static_cast<int32_t>(value); break;
        case SPC_PARAM_FLOAT: d.float_val.value = static_cast<float>(value); break;
        case SPC_PARAM_FLOAT64: d.float64_val.value = value; break;
        default: return false;
        }
        return p_.set_parameter(name, &d) == 0;
    }

    double get(const char* name)
    {
        SpcParameterDesc d{};
        if (p_.get_parameter(name, &d) != 0) return std::nan("");
        switch (d.type) {
        case SPC_PARAM_FLOAT: return d.float_val.value;
        case SPC_PARAM_FLOAT64: return d.float64_val.value;
        case SPC_PARAM_ENUM: return d.enum_val.value;
        default: return d.int_val.value;
        }
    }

    bool disabled(const char* name)
    {
        SpcParameterDesc d{};
        return p_.get_parameter(name, &d) == 0 && (d.flags & SPC_PARAM_FLAG_DISABLED) != 0;
    }

    int pushed(const char* name) { return pushes[spc::param_index(p_.descriptor(), name)]; }

    bool set_waypoint(double lat, double lon)
    {
        SpcListRow row{};
        std::snprintf(row.cells[0].string_val, SPC_LIST_CELL_STRING_MAX, "%s", "Here");
        row.cells[2].float64_val = lat;
        row.cells[3].float64_val = lon;
        return p_.params()->set_list("waypoints", &row, 1) == 0;
    }

    bool step(Table* table = nullptr, Gps* gps = nullptr, const char* enrichment = nullptr, Frame* out = nullptr)
    {
        SpcData inputs[3]{};
        if (table) {
            inputs[0].type = SPC_DATA_TABLE;
            inputs[0].table = &table->t;
        }
        SpcJson json{};
        if (enrichment) {
            json.json = enrichment;
            json.length = static_cast<uint32_t>(std::strlen(enrichment));
            inputs[1].type = SPC_DATA_JSON;
            inputs[1].json = &json;
        }
        if (gps) {
            inputs[2].type = SPC_DATA_TABLE;
            inputs[2].table = &gps->t;
        }
        SpcData outputs[1]{};
        if (p_.process(inputs, 3, outputs, 1) != 0 || !outputs[0].frame) return false;
        const SpcFrame* f = outputs[0].frame;
        if (out) {
            out->w = static_cast<int>(f->width);
            out->h = static_cast<int>(f->height);
            out->sequence = f->sequence;
            out->rgb.resize(static_cast<size_t>(f->width) * f->height * 3);
            for (uint32_t y = 0; y < f->height; ++y)
                std::memcpy(&out->rgb[static_cast<size_t>(y) * f->width * 3], f->data + static_cast<size_t>(y) * f->stride,
                            static_cast<size_t>(f->width) * 3);
        }
        return true;
    }

    void press(float x, float y, uint32_t button = SPC_MOUSE_BUTTON_LEFT) { input(SPC_UI_MOUSE_PRESS, x, y, button); }
    void move(float x, float y) { input(SPC_UI_MOUSE_MOVE, x, y, SPC_MOUSE_BUTTON_NONE); }
    void release(float x, float y) { input(SPC_UI_MOUSE_RELEASE, x, y, SPC_MOUSE_BUTTON_LEFT); }
    void click(float x, float y)
    {
        press(x, y);
        release(x, y);
    }
    // a press, a move dx pixels to the right of it and a release there
    void drag(float x, float y, float dx)
    {
        press(x, y);
        move(x + dx / 2, y);
        move(x + dx, y);
        release(x + dx, y);
    }

private:
    void input(SpcUiInputType type, float x, float y, uint32_t button)
    {
        SpcUiInput ev{};
        ev.type = type;
        ev.mouse.x = x / static_cast<float>(w_);
        ev.mouse.y = y / static_cast<float>(h_);
        ev.mouse.button = button;
        p_.vtable()->ui_input(p_.instance(), &ev);
    }

    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
    int w_ = kW, h_ = kH;
};

constexpr Plane kA{0x4ca7b1, 51.47, -0.45};
constexpr float kCx = kMapW / 2.f, kCy = kH / 2.f;

double shown_zoom(double lat) { return zoom_for_radius(50.0, lat); }

void an_empty_table_clears_the_map(const std::string& path)
{
    std::printf("an empty aircraft table\n");
    Table table;
    Node n;
    if (!n.open(path, {{"center_lat", kA.lat}, {"center_lon", kA.lon}}, &table)) return check(false, "opens");
    Frame none, some, after;
    n.step(nullptr, nullptr, nullptr, &none);
    table.fill({kA});
    n.step(&table, nullptr, nullptr, &some);
    table.fill({});
    n.step(&table, nullptr, nullptr, &after);
    const int x0 = kMapW / 2 - 15, y0 = kH / 2 - 15, x1 = kMapW / 2 + 15, y1 = kH / 2 + 15;
    check(!some.same(none, x0, y0, x1, y1), "an aircraft shows at the map's centre");
    check(after.same(none, x0, y0, x1, y1), "an empty table takes it off the map");
}

// 0 is unset, and the engine numbers such a frame itself, from 1
void its_frames_are_numbered_from_one(const std::string& path)
{
    std::printf("the frames' numbers\n");
    Table table;
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    Frame first, second;
    n.step(nullptr, nullptr, nullptr, &first);
    n.step(nullptr, nullptr, nullptr, &second);
    check(first.sequence == 1 && second.sequence == 2, "its frames are numbered from 1");
}

void radius_stays_open_in_auto_view(const std::string& path)
{
    std::printf("Auto view\n");
    Node n;
    if (!n.open(path, {{"view_mode", 0}}, nullptr)) return check(false, "opens");
    check(!n.disabled("radius"), "leaves Radius open, as the least the map shows");
    check(n.disabled("zoom") && n.disabled("center_lat"), "and closes Zoom and the centre");
}

void zoom_and_radius_on_the_sphere(const std::string& path)
{
    std::printf("zoom and radius\n");
    Node n;
    if (!n.open(path, {{"view_mode", 1}, {"center_lat", 10.0}, {"center_lon", 10.0}}, nullptr))
        return check(false, "opens");
    const bool radius_set = n.set("radius", 100.0);
    const double zoom = n.get("zoom");
    check(radius_set && close_to(zoom, zoom_for_radius(100.0, 10.0), 1e-3),
          "a radius of 100 km gives the zoom at which it reaches the map's nearer edge (" + std::to_string(zoom) + ")");
    const bool zoom_set = n.set("zoom", 9.0);
    const double radius = n.get("radius");
    check(zoom_set && close_to(radius, radius_for_zoom(9.0, 10.0), 1e-2),
          "zoom 9 gives the radius the map then reaches (" + std::to_string(radius) + " km)");
}

void a_narrow_view_gives_the_list_at_most_half(const std::string& path)
{
    std::printf("a view 320 wide\n");
    Node n;
    if (!n.open(path, {{"view_mode", 1}, {"center_lat", 10.0}, {"list_width", 150}}, nullptr, 320))
        return check(false, "opens");
    const bool radius_set = n.set("radius", 100.0);
    const double zoom = n.get("zoom");
    check(radius_set && close_to(zoom, zoom_for_radius(100.0, 10.0, 170), 1e-3),
          "a list 150 wide leaves the map 170 (zoom " + std::to_string(zoom) + ")");
    const bool wide_set = n.set("list_width", 220) && n.set("radius", 100.0);
    check(wide_set && close_to(n.get("zoom"), zoom_for_radius(100.0, 10.0, 160), 1e-3),
          "and one 220 wide takes half of it");
}

void the_view_is_given_once_at_start(const std::string& path)
{
    std::printf("start\n");
    {
        Node n;
        if (!n.open(path, {{"view_mode", 1}, {"center_lat", 10.0}, {"zoom", 8.0}, {"radius", 120.0}}, nullptr))
            return check(false, "opens");
        check(n.pushed("radius") <= 1, "gives the host the radius once (" + std::to_string(n.pushed("radius")) + ")");
        check(close_to(n.get("zoom"), 8.0, 1e-6) && close_to(n.get("radius"), radius_for_zoom(8.0, 10.0), 1e-2),
              "in Manual view keeps the zoom, with the radius that follows from it");
    }
    {
        Node n;
        if (!n.open(path, {{"view_mode", 0}, {"center_lat", 10.0}, {"zoom", 8.0}, {"radius", 120.0}}, nullptr))
            return check(false, "opens");
        check(close_to(n.get("radius"), 120.0, 1e-6) && close_to(n.get("zoom"), zoom_for_radius(120.0, 10.0), 1e-4),
              "in Auto view keeps the radius, with the zoom that follows from it");
    }
}

void a_drag_starts_from_the_view_on_show(const std::string& path)
{
    std::printf("a drag in Auto view\n");
    Table table;
    Node n;
    if (!n.open(path, {{"center_lat", 10.0}, {"center_lon", 10.0}}, &table)) return check(false, "opens");
    table.fill({kA});
    n.step(&table);
    n.drag(kCx, kCy, 20.f);
    n.step(&table);
    const double z = shown_zoom(kA.lat);
    check(close_to(n.get("center_lon"), dragged_lon(kA.lon, z, 20.0), 1e-5) && close_to(n.get("center_lat"), kA.lat, 1e-5),
          "moves the map from where it was on show");
    check(close_to(n.get("zoom"), z, 1e-4), "at the zoom on show");
}

void a_click_leaves_auto_view(const std::string& path)
{
    std::printf("a click in Auto view\n");
    Table table;
    Node n;
    if (!n.open(path, {{"center_lat", 10.0}, {"center_lon", 10.0}}, &table)) return check(false, "opens");
    table.fill({kA});
    n.step(&table);
    n.click(kCx + 100.f, kCy + 100.f);
    n.step(&table);
    const Plane moved{kA.icao, kA.lat, kA.lon + 1.0};
    table.fill({moved});
    n.step(&table);
    n.drag(kCx, kCy, 20.f);
    n.step(&table);
    check(close_to(n.get("center_lon"), dragged_lon(moved.lon, shown_zoom(moved.lat), 20.0), 1e-5),
          "the view still follows the aircraft after it");
}

void a_press_on_a_button_starts_no_drag(const std::string& path)
{
    std::printf("a press on Center GPS\n");
    Table table;
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    table.fill({kA});
    n.step(&table);
    n.step(&table);
    pushes.clear();
    n.press(16.f, 20.f);
    n.move(46.f, 50.f);
    n.move(76.f, 80.f);
    n.release(76.f, 80.f);
    n.step(&table);
    check(n.pushed("center_lon") == 0 && n.pushed("center_lat") == 0, "moves no map as it goes on");
}

void a_release_over_the_list_ends_a_drag(const std::string& path)
{
    std::printf("a drag that ends over the list\n");
    Table table;
    Node n;
    if (!n.open(path, {{"center_lat", 10.0}, {"center_lon", 10.0}}, &table)) return check(false, "opens");
    table.fill({kA});
    n.step(&table);
    const float over_list = kW - 100.f;
    n.press(kCx, kCy);
    n.move(kCx + 20.f, kCy);
    n.move(over_list, kCy);
    n.release(over_list, kCy);
    n.step(&table);
    const double ended = dragged_lon(kA.lon, shown_zoom(kA.lat), over_list - kCx);
    check(close_to(n.get("center_lon"), ended, 1e-5), "ends where the button comes up");
    n.move(100.f, kCy);
    n.step(&table);
    check(close_to(n.get("center_lon"), ended, 1e-5), "and the cursor moves the map no more");
}

// Auto view's zoom about centre_lat for two aircraft on one meridian, farther apart than Radius
double fitted_zoom(double centre_lat, double north_lat, double south_lat)
{
    const double y = tile_y(centre_lat, 0.0);
    const double span_y = 2.0 * std::max(tile_y(south_lat, 0.0) - y, y - tile_y(north_lat, 0.0)) * 1.1;
    return std::min(std::log2(kH / (span_y * 256.0)), shown_zoom(centre_lat));
}

void center_gps_keeps_the_zoom_on_show(const std::string& path)
{
    std::printf("Center GPS in Auto view\n");
    Table table;
    Gps gps(kA.lat, kA.lon);
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    n.lend_gps(gps);
    table.fill({{1, kA.lat + 0.5, kA.lon}, {2, kA.lat - 0.5, kA.lon}});
    n.step(&table, &gps);
    n.click(16.f, 20.f);
    n.step(&table, &gps);
    n.step(&table, &gps);
    check(close_to(n.get("center_lat"), kA.lat, 1e-9) && close_to(n.get("center_lon"), kA.lon, 1e-9), "centres the receiver");
    check(close_to(n.get("zoom"), fitted_zoom(kA.lat, kA.lat + 0.5, kA.lat - 0.5), 1e-4),
          "at the zoom on show (" + std::to_string(n.get("zoom")) + ")");
}

void a_list_click_keeps_the_zoom_on_show(const std::string& path)
{
    std::printf("a click in the list in Auto view\n");
    Table table;
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    const double mid = lat_of((tile_y(kA.lat + 0.5, 0.0) + tile_y(kA.lat - 0.5, 0.0)) / 2.0, 0.0);
    table.fill({{1, kA.lat + 0.5, kA.lon}, {2, kA.lat - 0.5, kA.lon}});
    n.step(&table);
    n.click(kW - 100.f, 36.f);
    n.step(&table);
    const double lat = n.get("center_lat");
    check(close_to(lat, kA.lat + 0.5, 1e-9) || close_to(lat, kA.lat - 0.5, 1e-9), "centres the aircraft clicked");
    check(close_to(n.get("zoom"), fitted_zoom(mid, kA.lat + 0.5, kA.lat - 0.5), 1e-4),
          "at the zoom on show (" + std::to_string(n.get("zoom")) + ")");
}

void auto_view_fits_the_aircraft_on_show(const std::string& path)
{
    std::printf("Auto view's zoom\n");
    {
        Table table;
        Node n;
        if (!n.open(path, {{"filter_alt_max", 20000}}, &table)) return check(false, "opens");
        table.fill({kA, {2, kA.lat + 2.0, kA.lon, 30000}});
        n.step(&table);
        n.drag(kCx, kCy, 20.f);
        n.step(&table);
        check(close_to(n.get("zoom"), shown_zoom(kA.lat), 1e-4), "fits only the aircraft the filters show");
    }
    {
        Table table;
        Node n;
        if (!n.open(path, {}, &table)) return check(false, "opens");
        table.fill({kA, {2, kA.lat + 0.0005, kA.lon}});
        n.step(&table);
        n.drag(kCx, kCy, 20.f);
        n.step(&table);
        check(close_to(n.get("zoom"), shown_zoom(kA.lat), 1e-3),
              "shows at least Radius around two aircraft close together (" + std::to_string(n.get("zoom")) + ")");
    }
}

bool ring_green(const Frame& f, int x, int y)
{
    const uint8_t* p = f.at(x, y);
    return p[1] > 200 && p[0] < 100 && p[2] < 100;
}

void range_rings(const std::string& path)
{
    std::printf("range rings\n");
    const std::vector<Setting> rings = {
        {"view_mode", 1}, {"range_ring_opacity", 1.0}, {"show_max_range", 0}, {"show_list", 0},
    };
    {
        Gps gps(kA.lat, kA.lon);
        auto settings = rings;
        settings.push_back({"zoom", 4.5});
        settings.push_back({"range_ring_interval", 1.0});
        Node n;
        if (!n.open(path, settings, nullptr)) return check(false, "opens");
        n.lend_gps(gps);
        Frame f;
        n.step(nullptr, &gps, nullptr, &f);
        long green = 0, all = 0;
        for (int y = 0; y < kH - 20; ++y)
            for (int x = 0; x < kW; ++x, ++all) green += ring_green(f, x, y);
        check(green * 4 < all, "at low zoom go further apart than the interval ("
                                   + std::to_string(100 * green / all) + "% of the map is ring)");
    }
    {
        constexpr int w = 1200, h = 1700;
        Gps gps(0.0, 10.0);
        auto settings = rings;
        settings.push_back({"zoom", 6.0});
        settings.push_back({"range_ring_interval", 100.0});
        Node n;
        if (!n.open(path, settings, nullptr, w, h)) return check(false, "opens");
        n.lend_gps(gps);
        Frame f;
        n.step(nullptr, &gps, nullptr, &f);
        const int row = h / 2 - static_cast<int>(1800.0 * pixels_per_km(0.0, 6.0));
        bool there = false;
        for (int y = row - 1; y <= row + 1; ++y) there |= ring_green(f, w / 2, y);
        check(there, "the ring at 1800 km is where the map's scale puts it, row " + std::to_string(row));
    }
}

// A BMP under the cache's .png name: imread goes by the content, not the name.
void write_tile(const std::filesystem::path& file)
{
    std::filesystem::create_directories(file.parent_path());
    constexpr uint32_t side = 256, row = side * 3, pixels = row * side;
    uint8_t header[54] = {'B', 'M'};
    const auto put = [&](int at, uint32_t v) {
        for (int i = 0; i < 4; ++i) header[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    put(2, 54 + pixels);
    put(10, 54);
    put(14, 40);
    put(18, side);
    put(22, side);
    header[26] = 1;
    header[28] = 24;
    put(34, pixels);
    std::vector<char> body(pixels);
    for (uint32_t y = 0; y < side; ++y)
        for (uint32_t x = 0; x < side; ++x)
            std::memset(&body[y * row + x * 3], (x % 2) ? 255 : 0, 3);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
}

void tiles_are_drawn_at_their_size(const std::string& path, const std::filesystem::path& cache)
{
    std::printf("tiles\n");
    // columns of one pixel, black and white by turns, on every tile on show
    for (int x = 545; x <= 556; ++x)
        for (int y = 336; y <= 345; ++y)
            write_tile(cache / "v2" / "127.0.0.1_9" / "10" / std::to_string(x) / (std::to_string(y) + ".png"));
    Node n;
    if (!n.open(path, {{"view_mode", 1}, {"zoom", 10.0}, {"center_lat", lat_of(340.4, 10.0)},
                       {"center_lon", lon_of(550.3, 10.0)}},
                nullptr))
        return check(false, "opens");
    Frame f;
    n.step(nullptr, nullptr, nullptr, &f);
    int off = 0;
    for (int x = 20; x < kMapW - 20; ++x) {
        const bool black = f.is(x, kH / 2, 0, 0, 0), white = f.is(x, kH / 2, 255, 255, 255);
        if (!(black || white) || f.is(x + 1, kH / 2, black ? 0 : 255, black ? 0 : 255, black ? 0 : 255)) ++off;
    }
    check(off == 0, "are drawn at their size, so their columns alternate across the map ("
                        + std::to_string(off) + " out of turn)");
}

void a_list_row_is_lit_only_under_the_cursor(const std::string& path)
{
    std::printf("the list\n");
    Table table;
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    table.fill({kA, {2, kA.lat + 0.5, kA.lon}});
    Frame before, under, after;
    n.step(&table, nullptr, nullptr, &before);
    n.move(kW - 100.f, 36.f);
    n.step(&table, nullptr, nullptr, &under);
    n.move(100.f, kCy);
    n.step(&table, nullptr, nullptr, &after);
    const int x = kMapW + 2, y = 24;
    check(!under.same(before, x, y, x + 1, y + 1), "lights the row under the cursor");
    check(after.same(before, x, y, x + 1, y + 1), "and no longer once the cursor leaves the list");
}

void delete_is_red(const std::string& path)
{
    std::printf("deleting a waypoint\n");
    Node n;
    if (!n.open(path, {{"view_mode", 1}, {"zoom", 10.0}, {"center_lat", kA.lat}, {"center_lon", kA.lon}}, nullptr))
        return check(false, "opens");
    if (!n.set_waypoint(kA.lat, kA.lon)) return check(false, "takes a waypoint");
    n.step();
    n.press(kCx, kCy, SPC_MOUSE_BUTTON_RIGHT);
    Frame f;
    n.step(nullptr, nullptr, nullptr, &f);
    long red = 0, blue = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            red += f.is(x, y, 220, 60, 60);
            blue += f.is(x, y, 60, 60, 220);
        }
    check(red > 100 && blue == 0, "asks with a red Delete (" + std::to_string(red) + " red, "
                                      + std::to_string(blue) + " blue pixels)");
}

void the_enrichment_registration_is_listed(const std::string& path)
{
    std::printf("the enrichment\n");
    Table table;
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    table.fill({kA});
    Frame without, with;
    n.step(&table, nullptr, R"({"enrichment":[{"icao":"4ca7b1","type":"Boeing 737-800"}]})", &without);
    n.step(&table, nullptr,
           R"({"enrichment":[{"icao":"4ca7b1","type":"Boeing 737-800","registration":"G-ABCD","icao_type":"B738"}]})",
           &with);
    check(!with.same(without, kMapW, 22, kW, 50), "lists the registration it gives");
}

void a_table_without_optional_fields(const std::string& path)
{
    std::printf("a table with only the address and the position\n");
    Table table(false);
    Node n;
    if (!n.open(path, {}, &table)) return check(false, "opens");
    table.fill({kA});
    Frame none, some;
    n.step(nullptr, nullptr, nullptr, &none);
    check(n.step(&table, nullptr, nullptr, &some), "is read without a fault");
    check(!some.same(none, kMapW / 2 - 15, kH / 2 - 15, kMapW / 2 + 15, kH / 2 + 15), "and its aircraft drawn");
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-adsb_display>\n", argv[0]);
        return 2;
    }
    const std::string path = argv[1];
    // unbuffered, so the lines before a fault reach the log
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // the plugin keeps tiles under the user's folder: a scratch one for this run
    const auto scratch = std::filesystem::temp_directory_path()
        / ("adsb_display_view_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(scratch);
#ifdef _WIN32
    _putenv_s("LOCALAPPDATA", scratch.string().c_str());
    const auto cache = scratch / "speculor" / "tiles";
#else
    setenv("HOME", scratch.string().c_str(), 1);
    const auto cache = scratch / ".speculor" / "tiles";
#endif

    an_empty_table_clears_the_map(path);
    its_frames_are_numbered_from_one(path);
    radius_stays_open_in_auto_view(path);
    zoom_and_radius_on_the_sphere(path);
    a_narrow_view_gives_the_list_at_most_half(path);
    the_view_is_given_once_at_start(path);
    a_drag_starts_from_the_view_on_show(path);
    a_click_leaves_auto_view(path);
    a_press_on_a_button_starts_no_drag(path);
    a_release_over_the_list_ends_a_drag(path);
    center_gps_keeps_the_zoom_on_show(path);
    a_list_click_keeps_the_zoom_on_show(path);
    auto_view_fits_the_aircraft_on_show(path);
    range_rings(path);
    tiles_are_drawn_at_their_size(path, cache);
    a_list_row_is_lit_only_under_the_cursor(path);
    delete_is_red(path);
    the_enrichment_registration_is_listed(path);
    // last: a fault there would end the run before the other checks report
    a_table_without_optional_fields(path);

    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
