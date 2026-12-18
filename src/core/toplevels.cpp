#include "toplevels.hpp"

#include <cstring>
#include <memory>
#include <wayland-client.h>

#include "ext-foreign-toplevel-list-v1-client-protocol.h"

namespace bs {

namespace {

struct Entry {
    ext_foreign_toplevel_handle_v1 *handle = nullptr;
    Toplevel toplevel;
    bool closed = false;
};

struct State {
    ext_foreign_toplevel_list_v1 *list = nullptr;
    // Listeners keep pointers to the entries.
    std::vector<std::unique_ptr<Entry>> entries;
};

void handle_closed(void *data, ext_foreign_toplevel_handle_v1 *) { static_cast<Entry *>(data)->closed = true; }
void handle_done(void *, ext_foreign_toplevel_handle_v1 *) {}
void handle_title(void *data, ext_foreign_toplevel_handle_v1 *, const char *title)
{
    static_cast<Entry *>(data)->toplevel.title = title;
}
void handle_app_id(void *data, ext_foreign_toplevel_handle_v1 *, const char *app_id)
{
    static_cast<Entry *>(data)->toplevel.app_class = app_id;
}
void handle_identifier(void *data, ext_foreign_toplevel_handle_v1 *, const char *identifier)
{
    static_cast<Entry *>(data)->toplevel.identifier = identifier;
}

const ext_foreign_toplevel_handle_v1_listener handle_listener = {handle_closed, handle_done, handle_title,
                                                                 handle_app_id, handle_identifier};

void list_toplevel(void *data, ext_foreign_toplevel_list_v1 *, ext_foreign_toplevel_handle_v1 *handle)
{
    auto *st = static_cast<State *>(data);
    st->entries.push_back(std::make_unique<Entry>());
    st->entries.back()->handle = handle;
    ext_foreign_toplevel_handle_v1_add_listener(handle, &handle_listener, st->entries.back().get());
}

void list_finished(void *, ext_foreign_toplevel_list_v1 *) {}

const ext_foreign_toplevel_list_v1_listener list_listener = {list_toplevel, list_finished};

void reg_global(void *data, wl_registry *reg, uint32_t id, const char *iface, uint32_t)
{
    auto *st = static_cast<State *>(data);
    if (!st->list && std::strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) == 0) {
        st->list = static_cast<ext_foreign_toplevel_list_v1 *>(
            wl_registry_bind(reg, id, &ext_foreign_toplevel_list_v1_interface, 1));
        ext_foreign_toplevel_list_v1_add_listener(st->list, &list_listener, st);
    }
}

void reg_remove(void *, wl_registry *, uint32_t) {}

const wl_registry_listener registry_listener = {reg_global, reg_remove};

} // namespace

std::vector<Toplevel> list_toplevels()
{
    wl_display *dpy = wl_display_connect(nullptr);
    if (!dpy)
        return {};
    State st;
    wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &registry_listener, &st);
    wl_display_roundtrip(dpy); // the globals
    if (st.list) {
        wl_display_roundtrip(dpy); // the toplevels
        wl_display_roundtrip(dpy); // their titles, app ids and identifiers
    }

    std::vector<Toplevel> out;
    for (auto &e : st.entries) {
        if (!e->closed && !e->toplevel.identifier.empty()) {
            e->toplevel.handle = out.size() + 1;
            out.push_back(std::move(e->toplevel));
        }
        ext_foreign_toplevel_handle_v1_destroy(e->handle);
    }
    if (st.list)
        ext_foreign_toplevel_list_v1_destroy(st.list);
    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);
    return out;
}

} // namespace bs
