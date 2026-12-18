#include "outputs.hpp"

#include <algorithm>
#include <cstring>
#include <wayland-client.h>

namespace bs {

namespace {

struct State {
    std::vector<Output> outputs;
    std::vector<wl_output *> handles;
};

void out_geometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *,
                  const char *, int32_t) {}

void out_mode(void *data, wl_output *, uint32_t flags, int32_t w, int32_t h, int32_t refresh)
{
    if (!(flags & WL_OUTPUT_MODE_CURRENT))
        return;
    auto *o = static_cast<Output *>(data);
    o->width = w;
    o->height = h;
    o->refresh_mhz = refresh;
}

void out_done(void *, wl_output *) {}
void out_scale(void *, wl_output *, int32_t) {}
void out_name(void *data, wl_output *, const char *name) { static_cast<Output *>(data)->name = name; }
void out_description(void *data, wl_output *, const char *d) { static_cast<Output *>(data)->description = d; }

const wl_output_listener output_listener = {out_geometry, out_mode,  out_done,
                                            out_scale,    out_name,  out_description};

void reg_global(void *data, wl_registry *reg, uint32_t id, const char *iface, uint32_t version)
{
    if (std::strcmp(iface, wl_output_interface.name) != 0 || version < 4)
        return;
    auto *st = static_cast<State *>(data);
    st->handles.push_back(static_cast<wl_output *>(wl_registry_bind(reg, id, &wl_output_interface, 4)));
}

void reg_remove(void *, wl_registry *, uint32_t) {}

const wl_registry_listener registry_listener = {reg_global, reg_remove};

} // namespace

std::vector<Output> list_outputs()
{
    wl_display *dpy = wl_display_connect(nullptr);
    if (!dpy)
        return {};
    State st;
    wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &registry_listener, &st);
    wl_display_roundtrip(dpy);

    // Reserve first: listeners keep pointers into the vector.
    st.outputs.resize(st.handles.size());
    for (size_t i = 0; i < st.handles.size(); ++i)
        wl_output_add_listener(st.handles[i], &output_listener, &st.outputs[i]);
    wl_display_roundtrip(dpy);

    for (auto *h : st.handles)
        wl_output_release(h);
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);

    std::sort(st.outputs.begin(), st.outputs.end(),
              [](const Output &a, const Output &b) { return a.name < b.name; });
    return st.outputs;
}

} // namespace bs
